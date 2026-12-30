"""Sleeves and trouser legs that a limb has slipped out of. The simulation cannot get the arm back in: once it is outside, its sleeve has no reason to return. What is missing is which side of the arm every point belongs to.
The reference pose knows it. A limb gets a middle line with a turning frame every 1.5 cm; a point remembers the direction it had around that line and may turn away from it only so far. A tube of cloth that keeps this
cannot lie beside the arm. No bone names, no garment names."""
import numpy as np
import warp as wp

STEP, WIDE = .015, .03


def unit(x): return x / np.maximum(np.linalg.norm(x, axis=-1, keepdims=True), 1e-9)


class Limb:
    """Middle line of the limb below bone l. bind, body: points of the character (metres), in the reference pose and at the keys."""

    def __init__(s, job, l, points, bind, joints):
        b = job.body; up = np.asarray(b.parent); top = b.W.argmax(1); size = np.bincount(top, minlength=len(up)).astype(float)
        for i in range(len(up) - 1, -1, -1):
            if up[i] >= 0: size[up[i]] += size[i]
        ch = [l]
        while True:                                                          # down to the bone where the limb splits up: the hand, the foot
            kids = [i for i in range(len(up)) if up[i] == ch[-1] and size[i] > 0]; big = max(kids, key=lambda i: size[i], default=None)
            if big is None or size[big] < .5 * size[ch[-1]] and len(kids) > 1 and size[big] < .5 * sum(size[i] for i in kids): break
            ch.append(big)
        s.chain = ch; J = joints[ch]; J = J[np.r_[True, np.linalg.norm(np.diff(J, axis=0), axis=1) > .005]]; s.v = points; X = bind[points]; d = unit(J[-1] - J[-2]) if len(J) > 1 else unit(X.mean(0) - J[0]); far = ((X - J[-1]) @ d).max()
        if far > .01: J = np.r_[J, [J[-1] + d * far]]
        hj = np.r_[0, np.linalg.norm(np.diff(J, axis=0), axis=1).cumsum()]; n = int(hj[-1] / STEP) + 1; s.h = np.linspace(0, hj[-1], n); s.C = np.stack([np.interp(s.h, hj, J[:, k]) for k in range(3)], 1); s.T = unit(np.gradient(s.C, axis=0)); a = np.zeros((n, 3)); a[0] = unit(np.cross(s.T[0], np.eye(3)[np.abs(s.T[0]).argmin()]))
        for i in range(1, n): a[i] = unit(a[i - 1] - s.T[i] * (a[i - 1] @ s.T[i]))
        s.A, s.B = a, np.cross(s.T, a); s.hv = s.h[np.linalg.norm(X[:, None] - s.C[None], axis=2).argmin(1)]; main = np.isin(top[points], ch); w = np.exp(-(s.hv[:, None] - np.minimum(s.h, s.hv[main].max())[None]) ** 2 / (2 * WIDE ** 2)) * main[:, None]; s.w = w / w.sum(0); s.X = X

    def place(s, body, twist):
        """Middle line [F, n, 3] and frames [F, n, 3, 3] (columns: two directions around the line, the line itself) at the keys."""
        x = body[:, s.v].astype(float); c0 = s.w.T @ s.X; c = np.einsum("vn,fvk->fnk", s.w, x); H = np.einsum("vn,fvi,vj->fnij", s.w, x, s.X, optimize=True) - np.einsum("fni,nj->fnij", c, c0); u, _, vt = np.linalg.svd(H); u[..., 2] *= np.sign(np.linalg.det(u @ vt))[..., None]; R = u @ vt
        line = c + np.einsum("fnij,nj->fni", R, s.C - c0); bind = np.stack([s.A, s.B, s.T], 2); own = R @ bind; T = own[..., 2]; F = own.copy()                       # own: turns with the skin
        a = own[:, 0, :, 0]
        for i in range(1, len(s.h)):                                         # free: the line's own frame, a turned wrist does not turn it
            t0, t1 = T[:, i - 1], T[:, i]; v = np.cross(t0, t1); k = 1 / (1 + np.maximum((t0 * t1).sum(1), -.99)); a = a + np.cross(v, a) + np.cross(v, np.cross(v, a)) * k[:, None]; a = unit(a - t1 * (a * t1).sum(1)[:, None]); F[:, i, :, 0] = a; F[:, i, :, 1] = np.cross(t1, a)
        t = np.arctan2((own[..., 0] * F[..., 1]).sum(-1), (own[..., 0] * F[..., 0]).sum(-1)); t = np.unwrap(np.unwrap(t, axis=1), axis=0) * twist; a = F[..., 0] * np.cos(t)[..., None] + F[..., 1] * np.sin(t)[..., None]; F[..., 0] = a; F[..., 1] = np.cross(T, a); return line, F

    def ring(s):
        """1 where the skin goes all the way round the line, 0 where the limb grows out of the body."""
        o = np.zeros(len(s.h))
        for i in range(len(o)):
            e = s.X[np.abs(s.hv - s.h[i]) < 2 * STEP] - s.C[i]
            if len(e) > 2: a = np.sort(np.arctan2(e @ s.B[i], e @ s.A[i])); o[i] = np.clip((170 - np.degrees(np.diff(np.r_[a, a[0] + 2 * np.pi]).max())) / 60, 0, 1)
        return o

    def skin(s, body, line, F, bins=36):
        """How far the skin reaches from the line in every direction [F, n, bins]."""
        x = body[:, s.v].astype(np.float32); t = np.arange(bins) * 2 * np.pi / bins; D = np.stack([np.cos(t), np.sin(t)]).astype(np.float32); r = np.zeros((len(x), len(s.h), bins), np.float32)
        for i in range(len(s.h)):
            q = np.abs(s.hv - s.h[i]) < 1.5 * STEP
            if q.any(): e = x[:, q] - line[:, i, None].astype(np.float32); r[:, i] = (np.einsum("fvk,fka->fva", e, F[:, i, :, :2].astype(np.float32)) @ D).max(1)
        return r


BINS = 36


@wp.kernel
def keep_round(q: wp.array[wp.vec3], qd: wp.array[wp.vec3], ids: wp.array[int], first: wp.array[int], h0: wp.array[float], a0: wp.array[float], near: wp.array[float], count: int, step: float, u: float, l0: wp.array[wp.vec3], l1: wp.array[wp.vec3],
               x0: wp.array[wp.vec3], x1: wp.array[wp.vec3], y0: wp.array[wp.vec3], y1: wp.array[wp.vec3], r: wp.array2d[float], free: float, gap: float, most: float, moved: wp.array[float]):
    """A point that has turned too far round its limb goes back, a little every step, until it is outside the skin on its own side."""
    i = wp.tid(); p = q[ids[i]]; best = float(1.0e9); at = int(0)
    for k in range(count):
        j = first[i] + k; d = wp.length(p - (l0[j] * (1.0 - u) + l1[j] * u)) + 0.5 * wp.abs(h0[i] - float(k) * step)
        if d < best: best = d; at = j
    c = l0[at] * (1.0 - u) + l1[at] * u; a = wp.normalize(x0[at] * (1.0 - u) + x1[at] * u); b = wp.normalize(y0[at] * (1.0 - u) + y1[at] * u); x = wp.dot(p - c, a); y = wp.dot(p - c, b)
    al = wp.atan2(y, x) - a0[i]; al = al - 2.0 * wp.pi * wp.floor((al + wp.pi) / (2.0 * wp.pi)); m = wp.abs(al)
    if m <= free: return
    th = a0[i] + wp.sign(al) * free * wp.clamp((wp.pi - m) / (wp.pi - free), 0.0, 1.0); z = th / (2.0 * wp.pi) * 36.0; z = z - 36.0 * wp.floor(z / 36.0); e = int(z) % 36; t = z - wp.floor(z); s = r[at, e] * (1.0 - t) + r[at, (e + 1) % 36] * t + gap - (x * wp.cos(th) + y * wp.sin(th))
    if s <= 0.0: return
    n = a * wp.cos(th) + b * wp.sin(th); w = wp.min(s, most) * near[i] * wp.clamp((m - free) / 0.2, 0.0, 1.0); q[ids[i]] = p + n * w; moved[i] = s; v = wp.dot(qd[ids[i]], n)
    if v < 0.0: qd[ids[i]] = qd[ids[i]] - n * v * near[i]


class Guard:
    """What keep_round needs for all sleeves. body: character at the simulation frames [F, B, 3], bind: character and cloth nodes in the reference pose, joints: bones there (metres)."""

    def __init__(s, job, cloth, body, bind, rest, joints, free=65., skinned=None):
        s.free = np.radians(free); s.limbs = [int(l) for l in np.unique(cloth.limb[(cloth.limb >= 0) & cloth.dyn])]; s.L, line, X, Y, R = [], [], [], [], []
        for l in s.limbs: L = Limb(job, l, np.where(cloth.body_limb == l)[0], bind, joints); c, F = L.place(body, 0.); s.L.append(L); line.append(c); X.append(F[..., 0]); Y.append(F[..., 1]); R.append(L.skin(body, c, F, BINS))
        s.count = max(len(L.h) for L in s.L); fill = lambda q: np.concatenate([np.concatenate([x, np.repeat(x[:, -1:], s.count - x.shape[1], 1)], 1) for x in q], 1); s.line, s.X, s.Y, s.R = (fill(q) for q in (line, X, Y, R)); s.nodes = np.where((cloth.limb >= 0) & cloth.dyn)[0]; s.of = np.array([s.limbs.index(l) for l in cloth.limb[s.nodes]])
        s.h0, s.a0, s.near = np.zeros(len(s.nodes)), np.zeros(len(s.nodes)), np.zeros(len(s.nodes))
        for k, L in enumerate(s.L):
            q = s.of == k; x = rest[s.nodes[q]]; i = np.linalg.norm(x[:, None] - L.C[None], axis=2).argmin(1); e = x - L.C[i]; s.a0[q] = np.arctan2((e * L.B[i]).sum(1), (e * L.A[i]).sum(1)); s.h0[q] = L.h[i]; s.near[q] = np.interp(L.h[i], L.h, L.ring())
        s.A0 = np.tile(s.a0, (len(body), 1)) if skinned is None else s.turn(skinned)[0]

    def turn(s, x):
        """Direction of the nodes round their limb at the frames, and how far from the line. x: [F, n, 3]"""
        o, r = np.zeros((len(x), len(s.nodes))), np.zeros((len(x), len(s.nodes))); f = np.arange(len(x))[:, None]
        for k, L in enumerate(s.L):
            q = np.where(s.of == k)[0]; p = x[:, s.nodes[q]]; a = k * s.count; best, at = np.full(p.shape[:2], 1e9), np.zeros(p.shape[:2], int)
            for j in range(len(L.h)): d = np.linalg.norm(p - s.line[:, a + j, None], axis=2) + .5 * np.abs(s.h0[q] - L.h[j]); m = d < best; best[m] = d[m]; at[m] = a + j
            e = p - s.line[f, at]; y, z = (e * s.Y[f, at]).sum(2), (e * s.X[f, at]).sum(2); o[:, q] = np.arctan2(y, z); r[:, q] = np.hypot(y, z)
        return o, r

    def wrong(s, x):
        """x: cloth nodes at the frames [F, n, 3] -> share of every sleeve on the wrong side of its limb [F, limbs]."""
        a = np.abs((s.turn(x)[0] - s.A0 + np.pi) % (2 * np.pi) - np.pi) > np.pi / 2; return np.stack([a[:, (s.of == k) & (s.near > .5)].mean(1) for k in range(len(s.L))], 1)

    def start(s, org, gap):
        v = lambda x: wp.array(x.astype(np.float32), dtype=wp.vec3); s.org, s.gap = org, gap; s.ids = wp.array(s.nodes, dtype=wp.int32); s.first = wp.array(s.of * s.count, dtype=wp.int32); s.g = [wp.array(x, dtype=float) for x in (s.h0, s.A0[0], s.near)]; s.moved = wp.zeros(len(s.nodes), dtype=float); s.now = [v(x[0]) for x in (s.line, s.line, s.X, s.X, s.Y, s.Y)]; s.r = wp.array(s.R[0], dtype=float)

    def frame(s, f):
        for a, x, g, o in zip(s.now, (s.line, s.line, s.X, s.X, s.Y, s.Y), (f - 1, f) * 3, (1, 1, 0, 0, 0, 0)): a.assign((x[g] - (s.org[g] if o else 0)).astype(np.float32))
        s.r.assign(s.R[f]); s.g[1].assign(s.A0[f].astype(np.float32))

    def step(s, q, qd, u, dt, speed=1.5): wp.launch(keep_round, dim=len(s.nodes), inputs=[q, qd, s.ids, s.first, *s.g, s.count, STEP, u, *s.now, s.r, s.free, s.gap, speed * dt, s.moved])


BAD, EARLY = .10, .5


def again(job, cloth, clip, g, tick, free=45.):
    """Second run of the sleeves that a limb has slipped out of. Only they are simulated again, with the guard, from a little before it happens; everything else keeps the first result, point for point.
    A sleeve that is fine is not touched at all. g: result of the first run [F, V, 3] -> g, what was done"""
    import vcb_sim
    from vcb_io import to_sim
    if not ((cloth.limb >= 0) & cloth.dyn).any(): return g, []
    b = job.body; at = lambda q: np.stack([cloth.mean(x) for x in q]); G = Guard(job, cloth, clip.body, to_sim(b.p), cloth.rest_nodes, to_sim(b.refw[:, 4:7]), free, at(clip.garm)); F = len(clip.body); n = max(1, int(round(.1 / clip.dt)))
    even = lambda w: np.stack([w[max(0, f - n):f + n + 1].mean(0) for f in range(F)]); first = even(G.wrong(at(g))); hit = first[clip.pre:].max(0) > BAD; info = []
    if not hit.any(): return g, []
    f0 = min(int(np.argmax(first[:, k] > BAD)) for k in np.where(hit)[0]); f0 = max(0, f0 - int(round(EARLY / clip.dt))); mask = np.isin(cloth.limb, [G.limbs[k] for k in np.where(hit)[0]]); new, sim = vcb_sim.simulate(job, cloth, clip, tick, (g, mask, f0, G)); second = even(G.wrong(at(new))); a = clip.pre
    for k in np.where(hit)[0]:
        better = second[a:, k].mean() < first[a:, k].mean(); info.append({"limb": b.bones[G.limbs[k]], "from": int(clip.frames[f0]), "wrong_before": round(float(first[a:, k].mean() * 100), 1), "wrong_after": round(float(second[a:, k].mean() * 100), 1), "kept": bool(better), "seconds": sim["seconds"]})
        if not better: v = cloth.V[(cloth.limb == G.limbs[k])[cloth.node[cloth.V]]]; new[:, v] = g[:, v]
    print("SLEEVES AGAIN", info, flush=True); return new, info
