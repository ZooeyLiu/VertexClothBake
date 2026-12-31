"""Job files written by the UE plugin -> posed vertices.

Spaces
  UE  : component space of the character, centimetres, left-handed, Z up (bones, bone fit, result).
  sim : metres, y mirrored so that it is right-handed, Z up (cloth simulation, checks).
Transforms are arrays [..., 10] = quaternion xyzw, translation, scale, combined the way FTransform does it.
"""
import json, os
import numpy as np

SEAM_JUMP, SEAM_REST = 1.0, 0.1                   # when a closed action counts as a loop: the speed may change by its usual size at most, and it must not stand still
PRE_BLEND, PRE_HOLD, RAMP = 1.0, 0.5, 1.0          # seconds: reference pose -> first pose, then hold it; a loop then speeds up from standing still to full speed


class BakeError(Exception):
    """A problem the user can do something about; the text is shown in the editor."""


def to_sim(p): return np.stack([p[..., 0], -p[..., 1], p[..., 2]], -1) / 100.0
def to_ue(p): return np.stack([p[..., 0], -p[..., 1], p[..., 2]], -1) * 100.0


# ---------- transforms ----------
def qmul(a, b):
    ax, ay, az, aw = np.moveaxis(a, -1, 0); bx, by, bz, bw = np.moveaxis(b, -1, 0)
    return np.stack([aw * bx + ax * bw + ay * bz - az * by, aw * by - ax * bz + ay * bw + az * bx,
                     aw * bz + ax * by - ay * bx + az * bw, aw * bw - ax * bx - ay * by - az * bz], -1)


def qrot(q, v):
    u, w = q[..., :3], q[..., 3:]; t = 2.0 * np.cross(u, v); return v + w * t + np.cross(u, t)


def qmat(q):
    x, y, z, w = np.moveaxis(q, -1, 0)
    return np.stack([np.stack([1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)], -1),
                     np.stack([2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)], -1),
                     np.stack([2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)], -1)], -2)


def matq(R):
    """Rotation matrices -> quaternions (largest of the four components first, so it is exact everywhere)."""
    m = np.asarray(R, float); sh = m.shape[:-2]; m = m.reshape(-1, 3, 3); q = np.zeros((len(m), 4)); t = np.trace(m, axis1=1, axis2=2)
    k = np.argmax(np.stack([m[:, 0, 0], m[:, 1, 1], m[:, 2, 2], t], 1), 1); i = np.where(k == 3)[0]
    s = np.sqrt(np.maximum(1e-30, 1 + t[i])) * 2
    q[i] = np.stack([(m[i, 2, 1] - m[i, 1, 2]) / s, (m[i, 0, 2] - m[i, 2, 0]) / s, (m[i, 1, 0] - m[i, 0, 1]) / s, s / 4], 1)
    for a in range(3):
        i = np.where(k == a)[0]; b, c = (a + 1) % 3, (a + 2) % 3
        s = np.sqrt(np.maximum(1e-30, 1 + m[i, a, a] - m[i, b, b] - m[i, c, c])) * 2
        q[i, a], q[i, b], q[i, c], q[i, 3] = s / 4, (m[i, b, a] + m[i, a, b]) / s, (m[i, c, a] + m[i, a, c]) / s, (m[i, c, b] - m[i, b, c]) / s
    return (q / np.linalg.norm(q, axis=1, keepdims=True)).reshape(sh + (4,))


def slerp(a, b, w):
    b = np.where((a * b).sum(-1, keepdims=True) < 0, -b, b); d = np.clip((a * b).sum(-1, keepdims=True), -1, 1); th = np.arccos(d); s = np.sin(th)
    near = s < 1e-6; s = np.where(near, 1, s); q = np.where(near, a + (b - a) * w, (np.sin((1 - w) * th) * a + np.sin(w * th) * b) / s)
    return q / np.linalg.norm(q, axis=-1, keepdims=True)


def compose(child, parent):
    q = qmul(parent[..., :4], child[..., :4]); q = q / np.linalg.norm(q, axis=-1, keepdims=True)
    return np.concatenate([q, qrot(parent[..., :4], parent[..., 7:] * child[..., 4:7]) + parent[..., 4:7], parent[..., 7:] * child[..., 7:]], -1)


def relative(world, parent):
    """Local transform so that compose(local, parent) == world."""
    c = np.concatenate([-parent[..., :3], parent[..., 3:4]], -1); s = parent[..., 7:]
    return np.concatenate([qmul(c, world[..., :4]), qrot(c, world[..., 4:7] - parent[..., 4:7]) / s, world[..., 7:] / s], -1)


def chain(local, parent):
    w = np.empty_like(local)
    for i, p in enumerate(parent): w[..., i, :] = local[..., i, :] if p < 0 else compose(local[..., i, :], w[..., p, :])
    return w


def matrix(x):
    m = np.zeros(x.shape[:-1] + (3, 4)); m[..., :3] = qmat(x[..., :4]) * x[..., None, 7:]; m[..., 3] = x[..., 4:7]; return m


def inverse(m):
    r = np.linalg.inv(m[..., :3]); return np.concatenate([r, -(r @ m[..., 3:])], -1)


# ---------- meshes ----------
class Mesh:
    """Rest shape, triangles, weights and skeleton of one skeletal mesh (LOD 0). UE splits a vertex at UV and normal seams; those copies are joined again."""

    def __init__(s, job, info):
        n, t, k = info["vertices"], info["triangles"], info["influences"]; raw = np.fromfile(os.path.join(job, info["file"]), dtype=np.uint8); o = 0

        def take(count, kind):
            nonlocal o
            a = np.frombuffer(raw, dtype=kind, count=count, offset=o); o += a.nbytes; return a
        p = take(n * 3, "<f4").reshape(n, 3).astype(float); tri = take(t * 3, "<i4").reshape(t, 3).astype(np.int64); b = take(n * k, "<i4").reshape(n, k).astype(np.int64); w = take(n * k, "<f4").reshape(n, k).astype(float)
        s.bones = [x["name"] for x in info["bones"]]; s.parent = np.array([x["parent"] for x in info["bones"]], int); J = len(s.bones)
        s.ref = take(J * 10, "<f4").reshape(J, 10).astype(float); s.ref[:, :4] /= np.linalg.norm(s.ref[:, :4], axis=1, keepdims=True); assert o == len(raw), "mesh file size"
        W = np.zeros((n, J)); np.add.at(W, (np.arange(n)[:, None], b), w); W /= np.maximum(W.sum(1, keepdims=True), 1e-9)
        key = np.concatenate([np.round(p, 3), np.round(W, 3)], 1); _, first, inv = np.unique(key, axis=0, return_index=True, return_inverse=True); inv = inv.reshape(-1)
        s.first, s.raw = first, inv; s.p, s.W = p[first], W[first]; tri = inv[tri]; tri = tri[(tri[:, 0] != tri[:, 1]) & (tri[:, 1] != tri[:, 2]) & (tri[:, 0] != tri[:, 2])]
        c = np.sort(tri, 1); _, u = np.unique(c, axis=0, return_index=True); s.tri = tri[np.sort(u)]
        s.refw = chain(s.ref, s.parent); s.inv = inverse(matrix(s.refw)); s.raw_vertices = n
        s.set_weights(s.W)

    def set_weights(s, W):
        s.W = W; s.used = np.where(W.sum(0) > 0)[0]
        # rest point in the frame of every bone that is used
        s.loc = np.einsum("jab,vb->vja", s.inv[s.used][:, :, :3], s.p) + s.inv[s.used][None, :, :, 3]

    def skin(s, world):
        """world [F, J, 10] -> points [F, V, 3] in UE space."""
        return moved(s.W[:, s.used], s.loc, lambda f: matrix(world[f][s.used]), len(world))


def moved(W, loc, bones, F):
    """Skinning. W: weights [V, J], loc: points seen from every bone [V, J, 3], bones(f): matrices of frame f [J, 3, 4] -> points [F, V, 3]. Only the bones a point really hangs on are worked out."""
    v, j = np.nonzero(W); w = W[v, j][:, None]; x = loc[v, j] * w; on, at = np.unique(v, return_index=True); out = np.zeros((F, len(W), 3))
    for f in range(F): m = bones(f)[j]; out[f, on] = np.add.reduceat(np.einsum("kab,kb->ka", m[:, :, :3], x) + w * m[:, :, 3], at, 0)
    return out


def outward(p, t):
    """Triangles in the order whose normals point out of the body (sign of the enclosed volume)."""
    a, b, c = p[t[:, 0]], p[t[:, 1]], p[t[:, 2]]; o = p.mean(0); return t if np.einsum("ij,ij->i", a - o, np.cross(b - o, c - o)).sum() > 0 else t[:, ::-1]


class Job:
    def __init__(s, path):
        s.path = path; s.near = None; s.req = json.load(open(os.path.join(path, "request.json"), encoding="utf-8-sig")); s.set = s.req["settings"]
        s.body, s.garment = Mesh(path, s.req["character"]), Mesh(path, s.req["garment"]); g, b = s.garment, s.body
        lower = {n.lower(): i for i, n in enumerate(b.bones)}; force_free = {n.lower() for n in s.set["free_bones"]}; force_fixed = {n.lower() for n in s.set["fixed_bones"]}
        s.link = np.array([lower.get(n.lower(), -1) if n.lower() not in force_free else -1 for n in g.bones])        # garment bone -> same bone of the character
        s.loose = np.array([k < 0 and n.lower() not in force_fixed for k, n in zip(s.link, g.bones)]); s.notes = []
        if (s.link >= 0).sum() == 0: raise BakeError("衣服和角色没有任何同名骨骼，衣服没法跟着身体走。请确认衣服是按这个角色绑定的。")
        if not s.loose.any(): raise BakeError("衣服的骨骼全部和角色同名，没有可以写入布料动画的衣服骨骼。")
        a, c = g.refw[s.link >= 0], b.refw[s.link[s.link >= 0]]; d = np.linalg.norm(a[:, 4:7] - c[:, 4:7], axis=1); ang = np.degrees(2 * np.arccos(np.clip(np.abs((a[:, :4] * c[:, :4]).sum(1)), 0, 1)))
        s.bind_gap = float(d.max()), float(ang.max())
        if d.max() > .5 or ang.max() > 2: s.notes.append("衣服和角色的初始姿势不一致：同名骨骼最多差 %.1f cm / %.1f 度，衣服可能会错位。" % s.bind_gap)
        if np.abs(g.ref[s.loose, 7:] - 1).max() > .01: raise BakeError("衣服骨骼带有缩放，目前只支持缩放为 1 的衣服骨骼。")
        s.free = np.clip(g.W[:, s.loose].sum(1), 0, 1); s.depth = np.full(len(g.bones), -1)
        for i, p in enumerate(g.parent):                                     # -1 = character bone, 0 = garment bone that hangs directly on the character, 1 = the next one of the chain ..
            if s.loose[i]: s.depth[i] = s.depth[p] + 1 if p >= 0 else 0
        s.chain = np.where(g.W.sum(0) > 0, s.depth + 1, 0)                   # length of the longest chain through a bone, end joints without weights do not count
        for i in range(len(g.bones) - 1, -1, -1):
            if s.loose[i] and g.parent[i] >= 0 and s.loose[g.parent[i]]: s.chain[g.parent[i]] = max(s.chain[g.parent[i]], s.chain[i])

    def carry(s, rounds=20):
        """Skin weights every garment point would have if it were glued to the skin beside it, evened out over the cloth. A lifted leg takes this place along, the bones of a skirt do not."""
        if s.near is None:
            import warp as wp
            from vcb_check import beside
            from vcb_weld import edge_counts
            g, b = s.garment, s.body; m = wp.Mesh(points=wp.array(b.p / 100, dtype=wp.vec3, device="cpu"), indices=wp.array(b.tri.reshape(-1), dtype=wp.int32, device="cpu")); f, u = wp.zeros(len(g.p), dtype=int, device="cpu"), wp.zeros(len(g.p), dtype=wp.vec3, device="cpu")
            wp.launch(beside, dim=len(g.p), inputs=[m.id, wp.array(g.p / 100, dtype=wp.vec3, device="cpu")], outputs=[f, u], device="cpu"); W = np.einsum("vk,vkj->vj", u.numpy().astype(float), b.W[b.tri[f.numpy()]]); E, _ = edge_counts(g.tri); n = np.maximum(np.bincount(E.reshape(-1), minlength=len(W)), 1)[:, None]
            on = np.where(W.any(0))[0]; w = W[:, on]          # evening out does not bring in other bones
            for _ in range(rounds): x = np.zeros_like(w); np.add.at(x, E[:, 0], w[E[:, 1]]); np.add.at(x, E[:, 1], w[E[:, 0]]); w = .5 * w + .5 * x / n
            W = np.zeros_like(W); W[:, on] = w
            W /= np.maximum(W.sum(1, keepdims=True), 1e-9); u = np.where(W.max(0) > 1e-4)[0]; W = W[:, u] / np.maximum(W[:, u].sum(1, keepdims=True), 1e-9); s.near = W, u, np.einsum("jab,vb->vja", b.inv[u][:, :, :3], g.p) + b.inv[u][None, :, :, 3]
        return s.near

    def carried(s, world):
        """world [F, J, 10] of the character -> the garment glued to the skin [F, V, 3] in UE space."""
        W, u, loc = s.carry(); return moved(W, loc, lambda f: matrix(world[f][u]), len(world))

    def body_keys(s, k):
        c = s.req["clips"][k]; J = len(s.body.bones); x = np.fromfile(os.path.join(s.path, c["file"]), "<f4").reshape(c["keys"], J, 10).astype(float); x[..., :4] /= np.linalg.norm(x[..., :4], axis=-1, keepdims=True); return x

    def carriers(s):
        """Bones of the character that move this garment: those it has weights on and all above them. An action may hold leftovers on bones of other clothes; they say nothing about whether it is a loop."""
        g = s.garment; on = g.W.max(0) > 0
        for i in range(len(g.parent) - 1, 0, -1):
            if on[i] and g.parent[i] >= 0: on[g.parent[i]] = True
        return [int(k) for i, k in enumerate(s.link) if on[i] and k >= 0]

    def garment_world(s, body_world):
        """Shared bones sit exactly on the character's bones, the others keep their reference pose under their parent."""
        g = s.garment; w = np.empty(body_world.shape[:-2] + (len(g.bones), 10))
        for i, p in enumerate(g.parent):
            if s.link[i] >= 0: w[..., i, :] = body_world[..., s.link[i], :]
            else: r = np.broadcast_to(g.ref[i], w[..., i, :].shape); w[..., i, :] = r if p < 0 else compose(r, w[..., p, :])
        return w

    def garment_local(s, world):
        g = s.garment; return np.stack([world[..., i, :] if p < 0 else relative(world[..., i, :], world[..., p, :]) for i, p in enumerate(g.parent)], -2)


class Clip:
    """One action: poses at the keys (for the bone fit) and points at the simulation frames, including the run-up.

    frames   : simulation frame numbers, 0 = first key. step = simulation frames per key.
    loop     : the action is repeated, period = simulation frames per round, drift = travel of the root per round.
    """

    def __init__(s, job, k, min_fps=60.0):
        c = job.req["clips"][k]; s.name, s.rate, x = c["name"], float(c["rate"]), job.body_keys(k); s.keys = K = len(x); s.info = c; s.notes = []
        if K < 3: raise BakeError("动画 %s 只有 %d 帧，太短，无法模拟。" % (s.name, K))
        s.step = max(1, int(np.ceil(min_fps / s.rate - 1e-3))); s.dt = 1.0 / (s.rate * s.step)
        ang = np.degrees(2 * np.arccos(np.clip(np.abs((x[0, :, :4] * x[-1, :, :4]).sum(-1)), 0, 1))); hop = np.linalg.norm(x[0, 1:, 4:7] - x[-1, 1:, 4:7], axis=-1); used = np.isin(np.arange(len(job.body.bones)), job.carriers())
        s.seam = float(ang[used].max()), float(hop[used[1:]].max()) if used[1:].any() else 0.0; closed = s.seam[0] < 1.0 and s.seam[1] < .5
        s.join = s.speed_at_seam(chain(x, job.body.parent)[:, used]); runs_on = s.join[0] < SEAM_JUMP and s.join[1] > SEAM_REST
        s.loop = {"auto": closed and runs_on, "loop": True, "once": False}[c["mode"]]
        if c["mode"] == "auto" and closed and not runs_on: s.notes.append("首尾姿势一样，但动作在接缝处%s，所以按“单次动作”只演一遍。如果它其实是循环动作，请把播放方式改成“循环动作”。" % ("是停住的" if s.join[1] <= SEAM_REST else "速度接不上"))
        if s.loop and not closed: s.notes.append("选了循环，但动画首尾姿势相差 %.1f 度 / %.1f cm，接缝处身体本身就会跳。" % s.seam)
        rounds = max(2, int(job.set["loop_rounds"])) if s.loop else 1; s.body_local = x
        # run-up of an action played once: reference pose -> first pose -> hold; the root already travels with the speed it has at the first key
        # run-up of a loop: reference pose -> the pose 'lead' frames before the first key -> hold -> the same loop played faster and faster, until it arrives at the first key at full speed. Starting at once tangles the sleeves
        n0, n1 = int(round(PRE_BLEND / s.dt)), int(round(PRE_HOLD / s.dt)); pre = n0 + n1; f = np.arange(-pre, 0); w = np.clip((f + pre) / n0, 0, 1); w = (w * w * (3 - 2 * w))[:, None, None]
        v = (x[1, 0, 4:7] - x[0, 0, 4:7]) * s.rate; L = np.empty((pre,) + x.shape[1:]); ref = job.body.ref[None]; lead = max(1, int(round(RAMP / 2 / s.dt / s.step))) * s.step if s.loop else 0; turn, at = divmod(-lead, (K - 1) * s.step); go = x[at // s.step]
        L[..., :4] = slerp(np.broadcast_to(ref[..., :4], L[..., :4].shape), np.broadcast_to(go[None, :, :4], L[..., :4].shape), w); L[..., 4:] = ref[..., 4:] + (go[None, :, 4:] - ref[..., 4:]) * w; L[:, 0] = go[0]
        if s.loop: L[:, 0, 4:7] += (x[-1, 0, 4:7] - x[0, 0, 4:7]) * turn
        else: L[:, 0, 4:7] += v * (f * s.dt)[:, None]
        back = x[0].copy(); back[0, 4:7] -= v / s.rate; world = chain(np.concatenate([L, back[None], x]), job.body.parent); gw = job.garment_world(world)
        B, G = to_sim(job.body.skin(world)), to_sim(np.concatenate([job.garment.skin(gw), job.carried(world)], 1)); s.garment_world_keys = gw[pre + 1:]; kb, kg = B[pre:], G[pre:]
        s.drift = to_sim(x[-1, 0, 4:7] - x[0, 0, 4:7]) if s.loop else np.zeros(3)

        def between(P):                                                  # smooth curve through the keys; straight lines between keys would shake the cloth
            m = s.step; end = P[2] + s.drift if s.loop else 2 * P[-1] - P[-2]; Q = np.concatenate([P, end[None]]); out = np.empty(((K - 1) * m + 1,) + P.shape[1:])
            if s.loop: Q[0] = P[-2] - s.drift
            for i in range(K - 1):
                a, b, c_, d = Q[i], Q[i + 1], Q[i + 2], Q[i + 3]
                for j in range(m): t = j / m; out[i * m + j] = .5 * (2 * b + (c_ - a) * t + (2 * a - 5 * b + 4 * c_ - d) * t * t + (3 * b - a - 3 * c_ + d) * t ** 3)
            out[-1] = P[-1]; return out
        ab, ag = between(kb), between(kg); s.period = (K - 1) * s.step
        rep = lambda q: np.concatenate([q[:-1] + s.drift * r for r in range(rounds)] + [q[-1:] + s.drift * (rounds - 1)]) if rounds > 1 else q

        def ramp(q):                                                     # smooth increase of the playing speed from 0 to 1 over 2 * lead frames
            u = np.arange(1, 2 * lead) / max(1, 2 * lead); at = lead * (2 * u ** 3 - u ** 4) - lead; i = np.floor(at).astype(int); t = (at - i)[:, None, None]; a, b, c_, d = (q[(i + k) % s.period] + s.drift * ((i + k) // s.period)[:, None, None] for k in (-1, 0, 1, 2))
            return .5 * (2 * b + (c_ - a) * t + (2 * a - 5 * b + 4 * c_ - d) * t * t + (3 * b - a - 3 * c_ + d) * t ** 3)
        if lead: B, G = np.concatenate([B[:pre], ramp(ab)]), np.concatenate([G[:pre], ramp(ag)]); pre = len(B)
        s.body = np.concatenate([B[:pre], rep(ab)]); s.garm = np.concatenate([G[:pre], rep(ag)]); s.frames = np.arange(-pre, len(s.body) - pre); s.pre, s.rounds = pre, rounds
        n = len(job.garment.p); s.garm, s.carry = s.garm[:, :n], s.garm[:, n:]; s.body_keys, s.garm_keys = kb[1:], kg[1:, :n]          # garm: moved by its own bones, carry: glued to the skin

    def speed_at_seam(s, w):
        """A gesture that starts and ends in the same standing pose looks like a loop, but its movement does not run on. -> change of speed from the last step to the first one, speed at the seam; both as a share of the usual speed of the action."""
        p = w[:, :, 4:7] - w[:, :1, 4:7]; v = np.diff(p, axis=0); usual = max(np.linalg.norm(v, axis=2).mean(), 1e-6); return float(np.linalg.norm(v[0] - v[-1], axis=1).mean() / usual), float((np.linalg.norm(v[0], axis=1).mean() + np.linalg.norm(v[-1], axis=1).mean()) / 2 / usual)

    def pick(s, q, moving):
        """Simulated points of all frames -> points at the keys. A loop uses its last round, whose end is blended into its beginning."""
        a = s.pre
        if s.loop:
            N = s.period; a = s.pre + (s.rounds - 1) * N; x = q[a:a + N + 1].copy(); y = q[a - N:a + 1] + s.drift; b = max(2, int(round(N * .4))); w = np.clip((np.arange(N + 1) - (N - b)) / b, 0, 1); w = (w * w * (3 - 2 * w))[:, None, None]
            s.round_gap = float(np.percentile(np.linalg.norm(q[a + N] - s.drift - q[a], axis=1)[moving], 95) * 100); x = x * (1 - w) + y * w; x = x - s.drift * (s.rounds - 1); return x[::s.step]
        s.round_gap = 0.0; return q[a::s.step]
