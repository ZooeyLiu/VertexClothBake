"""Simulated points -> rotations of the garment's own bones. Mesh, hierarchy, bone lengths and every bone of the character stay as they are.

Per frame: smallest area-weighted squared point distance + weak pull to the reference pose + smoothness over time + push-out of points inside the body.
Damped Gauss-Newton with exact derivatives. Works in UE space (centimetres); rotations are column-vector matrices."""
import os, pickle, sys, time
import numpy as np
from vcb_io import BakeError, matrix, qmat

PRIOR, CONTACT = .005, 60.0


def exp(v):
    a = np.linalg.norm(v, axis=-1)[..., None, None]; K = np.zeros(v.shape[:-1] + (3, 3)); K[..., 0, 1], K[..., 0, 2], K[..., 1, 0], K[..., 1, 2], K[..., 2, 0], K[..., 2, 1] = -v[..., 2], v[..., 1], v[..., 2], -v[..., 0], -v[..., 1], v[..., 0]
    s = np.where(a < 1e-8, 1.0, np.sin(a) / np.maximum(a, 1e-12)); c = np.where(a < 1e-8, 0.5, (1 - np.cos(a)) / np.maximum(a, 1e-12) ** 2); return np.eye(3) + s * K + c * (K @ K)


def log(R):
    q = np.stack([R[..., 2, 1] - R[..., 1, 2], R[..., 0, 2] - R[..., 2, 0], R[..., 1, 0] - R[..., 0, 1]], -1) / 2; c = np.clip((np.trace(R, axis1=-2, axis2=-1) - 1) / 2, -1, 1); s = np.linalg.norm(q, axis=-1); a = np.arctan2(s, c); out = q * np.where(s < 1e-7, 1.0, a / np.maximum(s, 1e-12))[..., None]
    for k in zip(*np.where((s < 1e-4) & (c < 0))): w, U = np.linalg.eigh((R[k] + R[k].T) / 2); out[k] = U[:, -1] * a[k]
    return out


def ortho(R): U, _, Vt = np.linalg.svd(R); d = np.linalg.det(U @ Vt); U[..., :, 2] *= d[..., None]; return U @ Vt


def area(p, t):
    a = np.linalg.norm(np.cross(p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]]), axis=1) / 6; w = np.zeros(len(p))
    for k in range(3): np.add.at(w, t[:, k], a)
    return w


class Rig:
    """active: garment bones to solve. v: points the solve looks at (simulated pieces only).
    A point hangs on four bones at most and on the chains above them, so nearly all of its derivatives are zero. Points that need the same bones stand next to each other and only these
    derivatives are worked out; the sums are the same as with all the zeros."""

    def __init__(s, g, world, loose, moving, use, active=None):
        J = len(g.bones); s.parent = g.parent; W = g.W; reach = W[moving].sum(0)
        s.active = np.array([i for i in range(J) if loose[i] and reach[i] > .05 and g.parent[i] >= 0], int)            # bones that hold simulated cloth; the others keep their reference pose
        if active is not None: s.active = active
        s.WR, s.Wt, s.M = None, None, matrix(world); s.J = J; anc = np.eye(J, dtype=bool)
        for i, p in enumerate(g.parent):
            if p >= 0: anc[i] |= anc[p]
        s.sub = anc[:, s.active].T.astype(float); v = np.where((W[:, s.active].sum(1) > 1e-6) & use)[0]; s.carry = np.where(s.sub.any(0))[0]; s.fixed = np.setdiff1d(np.arange(J), s.carry); s.v = v = v[s.sort(W[np.ix_(v, s.carry)] != 0)]
        full = np.zeros((len(g.p), J, 3)); full[:, g.used] = g.loc; s.cl = full[np.ix_(s.v, s.carry)]; s.fl = full[np.ix_(s.v, s.fixed)]; s.cv = W[np.ix_(s.v, s.carry)]; s.fw = W[np.ix_(s.v, s.fixed)]
        s.Rrest = qmat(g.ref[s.active, :4]); s.Lrest = qmat(g.ref[:, :4]); s.tref = g.ref[:, 4:7]; s.trest = s.tref[s.active]; s.order = [int(i) for i in s.carry]; s.k = {int(i): k for k, i in enumerate(s.active)}
        depth = anc.sum(1); s.levels = [np.array([i for i in s.order if depth[i] == d]) for d in sorted(set(depth[s.carry]))]
        q, b = np.nonzero(s.cv); s.pb, s.pw = s.carry[b], s.cv[q, b]; s.pl = s.cl[q, b] * s.pw[:, None]; s.ps = np.searchsorted(q, np.arange(len(v)))          # every point with every bone it hangs on
        n, K, A = len(v), max(len(c) for _, _, c in s.groups), len(s.active); s.idx = np.full((n, K), A); slot = np.full((n, A), -1)
        for a, e, c in s.groups: s.idx[a:e, :len(c)] = c; slot[a:e, c] = np.arange(len(c))
        s.ep, a = np.nonzero(s.sub.T[s.pb]); s.es = q[s.ep] * K + slot[q[s.ep], a]; assert slot[q[s.ep], a].min() >= 0; s.wk = np.bincount(s.es, s.pw[s.ep], n * K).reshape(n, K); s.blocks = []
        for a, e, c in s.groups: i = (3 * c[:, None] + np.arange(3)).ravel(); s.blocks.append((a, e, len(c), (i[:, None] * 3 * A + i).ravel()))

    def sort(s, on):
        """on: points x carried bones. -> order of the points; groups: from, to, columns."""
        need, of = np.unique(on.astype(float) @ s.sub[:, s.carry].T > 0, axis=0, return_inverse=True); sets, home = [], np.zeros(len(need), int)
        for k in np.argsort(-need.sum(1), kind="stable"):
            fit = [i for i, c in enumerate(sets) if not (need[k] & ~c).any()]
            if fit: home[k] = min(fit, key=lambda i: sets[i].sum())
            else: home[k] = len(sets); sets.append(need[k])
        g = home[of.ravel()]; o = np.argsort(g, kind="stable"); e = np.r_[0, np.cumsum(np.bincount(g, minlength=len(sets)))]; s.groups = [(int(e[i]), int(e[i + 1]), np.where(c)[0]) for i, c in enumerate(sets)]; return o

    def frame(s, f): s.WR, s.Wt = s.M[f, :, :, :3].copy(), s.M[f, :, :, 3].copy(); s.base = np.einsum("vj,jab,vjb->va", s.fw, s.WR[s.fixed], s.fl, optimize=True) + s.fw @ s.Wt[s.fixed]

    def fk(s, R):
        WR, Wt, L = s.WR.copy(), s.Wt.copy(), s.Lrest.copy(); L[s.active] = R
        for i in s.levels: p = s.parent[i]; Wt[i] = np.einsum("kab,kb->ka", WR[p], s.tref[i]) + Wt[p]; WR[i] = WR[p] @ L[i]
        return WR, Wt

    def skin(s, R): WR, Wt = s.fk(R); c = np.einsum("kab,kb->ka", WR[s.pb], s.pl) + s.pw[:, None] * Wt[s.pb]; return s.base + np.add.reduceat(c, s.ps, 0), (c, WR, Wt)

    def levers(s, c, Wt):
        """What a turn of a bone moves, seen from the pivot of the bone: a small turn t moves the point by t x lever. [points, columns of its group, 3]"""
        n, K = s.idx.shape; m = np.stack([np.bincount(s.es, c[s.ep, j], n * K) for j in range(3)], 1).reshape(n, K, 3); return m - s.wk[..., None] * np.concatenate([Wt[s.active], np.zeros((1, 3))])[s.idx]

    def normal(s, m, root, e):
        """D^T M D and D^T M e of the point distances. root: square root of the masses, e: distances times mass."""
        n, K = s.idx.shape; A = len(s.active); D = np.zeros((n, 3, K, 3)); x, y, z = np.moveaxis(m * root[:, None, None], 2, 0); H = np.zeros(9 * A * A); D[:, 0, :, 1], D[:, 0, :, 2], D[:, 1, :, 0], D[:, 1, :, 2], D[:, 2, :, 0], D[:, 2, :, 1] = z, -y, -z, x, y, -x
        for a, b, k, at in s.blocks: d = D[a:b, :, :k].reshape(3 * (b - a), 3 * k); H[at] += (d.T @ d).ravel()
        t = cross(m, e[:, None]); i = s.idx.ravel(); return H.reshape(3 * A, 3 * A), np.stack([np.bincount(i, t[..., j].ravel(), A + 1)[:A] for j in range(3)], 1).ravel()

    def rows(s, m, I, w, nr):
        """Derivatives of the distance of samples (w on three points I) along nr."""
        A = len(s.active); D = np.zeros((len(I), A + 1, 3)); r = np.arange(len(I))[:, None]
        for k in range(3): D[r, s.idx[I[:, k]]] += cross(m[I[:, k]], nr[:, None]) * w[:, k, None, None]
        return D[:, :A].reshape(len(I), 3 * A)


def cross(a, b): return np.stack([a[..., 1] * b[..., 2] - a[..., 2] * b[..., 1], a[..., 2] * b[..., 0] - a[..., 0] * b[..., 2], a[..., 0] * b[..., 1] - a[..., 1] * b[..., 0]], -1)


def solve(rig, f, Y, mass, R, smooth=0.0, nb=None, body=None, iters=40):
    rig.frame(f); A = len(rig.active); par = rig.parent[rig.active]; root = np.sqrt(mass); ms = (mass[body[1]] * body[2]).sum(1) if body is not None else None

    def cost(R):
        """-> cost, and everything the next step needs of this pose."""
        X, st = rig.skin(R); e = Y - X; a = log(R @ np.swapaxes(rig.Rrest, 1, 2)); b = gap = nr = None; c = mass @ (e ** 2).sum(1) + PRIOR * (a ** 2).sum()
        if nb is not None: b = log(R @ np.swapaxes(nb, 1, 2)); c += (np.reshape(smooth, (-1, 1)) * b ** 2).sum() if np.ndim(smooth) else smooth * (b ** 2).sum()
        if body is not None: q, I, w, cl = body; d, nr = q(np.einsum("sk,ska->sa", w, X[I])); gap = np.maximum(0, cl - d); c += CONTACT * (ms * gap * gap).sum()
        return c, (e, st, a, b, gap, nr)
    c0, now = cost(R); lam = 1e-6
    for it in range(iters):
        e, (c, WR, Wt), a, b, gap, nr = now; m = rig.levers(c, Wt); H, g = rig.normal(m, root, e * mass[:, None])
        if body is not None:
            k = gap > 0
            if k.any(): Dn = rig.rows(m, body[1][k], body[2][k], nr[k]); mc = CONTACT * ms[k]; H += (Dn.T * mc) @ Dn; g += Dn.T @ (mc * gap[k])
        P = np.swapaxes(ortho(WR[par]), 1, 2); i = np.arange(3 * A)          # world increment -> parent frame
        for w, t in ((PRIOR, a),) + (((smooth, b),) if nb is not None else ()): w = np.repeat(w, 3) if np.ndim(w) else w; H[i, i] += w; g -= w * np.einsum("kba,kb->ka", P, t).ravel()
        step = np.linalg.solve(H + lam * np.eye(len(H)), g); m = np.linalg.norm(step.reshape(-1, 3), axis=1).max(); step *= min(1, .4 / max(m, 1e-12)); ok = False
        for l in range(8):
            R1 = ortho(exp(np.einsum("kab,kb->ka", P, (step * .5 ** l).reshape(-1, 3))) @ R); c1, new = cost(R1)
            if c1 < c0: ok = True; break
        if not ok: break
        done = c0 - c1 < 1e-6 * max(c0, 1e-9); R, c0, now = R1, c1, new
        if done: break
    return R, c0


def patch_start(rig, f, Y, mass):
    """First guess: turn every bone towards the patch of cloth it dominates, parents first."""
    rig.frame(f); R = np.zeros_like(rig.Rrest); WR = rig.WR.copy(); col = {int(i): k for k, i in enumerate(rig.carry)}
    for i in rig.order:
        if i not in rig.k: WR[i] = WR[rig.parent[i]] @ rig.Lrest[i]; continue
        k = rig.k[i]; w = mass * rig.cv[:, col[i]] ** 2; m = w > 0; P = WR[rig.parent[i]]
        if m.sum() < 3: R[k] = rig.Rrest[k]; WR[i] = P @ R[k]; continue
        w, x, y = w[m], rig.cl[m, col[i]], Y[m]; x = x - w @ x / w.sum(); y = y - w @ y / w.sum(); H = (x.T * w) @ y + .02 * np.trace((x.T * w) @ x) * (P @ rig.Rrest[k]).T
        U, _, Vt = np.linalg.svd(H); Q = Vt.T @ np.diag([1, 1, np.sign(np.linalg.det(Vt.T @ U.T))]) @ U.T; WR[i] = Q; R[k] = ortho(ortho(P).T @ Q)
    return R


W = {}


def _mute():
    """A program without a window has nowhere to print to, and Warp prints when it starts."""
    if sys.stdout is None: sys.stdout = open(os.devnull, "w", encoding="utf-8")
    if sys.stderr is None: sys.stderr = sys.stdout


def _warm(_):
    """The first work of a helper: load what the solve needs. The short wait keeps one helper from doing this for the others."""
    import warp as wp
    import vcb_check
    wp.config.quiet = True; wp.init(); wp.load_module(vcb_check, device="cpu"); time.sleep(.5)


def _run(a):
    """One piece of work in a helper program. What all pieces of a solve share is read from a file, once per solve."""
    shared, fn, x = a
    if W.get("file") != shared:
        with open(shared, "rb") as h: rig, Y, mass, body = pickle.load(h)
        W.clear(); W.update(file=shared, rig=rig, Y=Y, mass=mass, body=body, bq={})
    return fn(x)


class Helpers:
    """The programs that share the work of the solve. Started once per bake and without a window: the bake itself has no console, so every python.exe would open one of its own."""
    one = None

    def __init__(s):
        import multiprocessing as mp
        cpu = os.cpu_count() or 4; s.split = min(8, max(1, cpu - 4)); s.n = max(s.split, min(12, cpu // 2)); os.environ.update(OPENBLAS_NUM_THREADS="1", MKL_NUM_THREADS="1", OMP_NUM_THREADS="1"); quiet = os.path.join(os.path.dirname(sys.executable), "pythonw.exe")
        mp.set_executable(quiet if os.path.exists(quiet) else sys.executable); s.late = mp.TimeoutError; s.pool = mp.get_context("spawn").Pool(s.n, _mute); s.ids = {p.pid for p in s.pool._pool}; s.solves = 0; s.pool.map_async(_warm, range(s.n), 1)

    @classmethod
    def get(cls):
        if cls.one is None: cls.one = cls()
        return cls.one

    def each(s, shared, fn, work, wait):
        """Results in any order. A helper that was closed from outside would leave the bake waiting for ever, so that is an error."""
        it = s.pool.imap_unordered(_run, [(shared, fn, x) for x in work])
        while True:
            try: yield it.next(timeout=2)
            except StopIteration: return
            except s.late:
                wait()
                if {p.pid for p in s.pool._pool} != s.ids: s.pool.terminate(); Helpers.one = None; raise BakeError("反算骨骼的子程序被中途关掉了，请重新烘焙。")          # the next clip starts new ones


def _query(f):
    if f not in W["bq"]:
        import warp as wp
        from vcb_check import near
        wp.config.quiet = True; B, t, I, w, cl = W["body"]; mesh = wp.Mesh(points=wp.array(B[f], dtype=wp.vec3, device="cpu"), indices=wp.array(t.reshape(-1).astype(np.int32), dtype=wp.int32, device="cpu"), support_winding_number=True)

        def q(X, mesh=mesh):
            n = len(X); d, m = wp.zeros(n, dtype=float, device="cpu"), wp.zeros(n, dtype=wp.vec3, device="cpu"); wp.launch(near, dim=n, inputs=[mesh.id, wp.array(X, dtype=wp.vec3, device="cpu"), d, m], device="cpu"); return d.numpy().astype(float), m.numpy().astype(float)
        W["bq"][f] = (q, I, w, cl)
    return W["bq"][f]


def _alone(f): g = W["rig"]; r, c = solve(g, f, W["Y"][f], W["mass"], patch_start(g, f, W["Y"][f], W["mass"]), iters=60); return f, r, c


def _chain(a):
    fs, R, C = a; g, out = W["rig"], []; pr = R[0]
    for k in range(1, len(fs)):
        f = fs[k]; r, c = solve(g, f, W["Y"][f], W["mass"], pr, iters=30)
        if c < C[k] * .999: pr = r; out.append((f, r, c))
        else: pr = R[k]
    return out


def _smooth(a):
    f, r, rp, rn, sm = a; mid = np.einsum("kab,kbc->kac", exp(.5 * log(rn @ np.swapaxes(rp, 1, 2))), rp); q, _ = solve(W["rig"], f, W["Y"][f], W["mass"], r, sm, mid, _query(f), iters=8); return f, q


def calm(R, body, rate, loop, most=.133, least=.02, still=.15, own=1.0):
    """Smoothing in time of the finished rotations [K, bones, 3, 3]; nothing is delayed, every key becomes a weighted mean of its neighbours. The solve finds a slightly different pose at every key even when the cloth rests.
    The width (seconds) is `most` while the body stands still and shrinks to `least` as soon as the body (still: m/s at which it is halved) or the bone itself (own: rad/s) really moves, so that a swing is kept."""
    K, M = R.shape[:2]
    if K < 5: return R

    def mean(s):
        r = min(int(np.ceil(3 * s.max())), K - 1); q = np.arange(-r, r + 1); i = np.arange(K)[:, None] + q
        if loop: i = i % K
        else: i = np.abs(i); i = np.where(i >= K, 2 * K - 2 - i, i)
        w = np.exp(-q[None, :, None] ** 2 / (2 * np.maximum(s, 1e-3)[:, None] ** 2)); w /= w.sum(1, keepdims=True); A = np.concatenate([np.einsum("ktb,ktbxy->kbxy", w[a:a + 100], R[i[a:a + 100]]) for a in range(0, K, 100)])
        u, _, vt = np.linalg.svd(A); u[..., 2] *= np.sign(np.linalg.det(u @ vt))[..., None]; return u @ vt

    k = np.arange(K); a, b = ((k - 1) % K, (k + 1) % K) if loop else (np.maximum(k - 1, 0), np.minimum(k + 1, K - 1)); gap = np.where(loop | ((k > 0) & (k < K - 1)), 2, 1) / rate
    speed = lambda x, y: np.percentile(np.linalg.norm(x - y, axis=2), 90, axis=1) * rate; before = speed(body, body[a]); before[0] = before[0] if loop else before[1]
    n = max(1, round(.133 * rate)); near = (k[:, None] + np.arange(-n, n + 1)); near = near % K if loop else np.clip(near, 0, K - 1); v = before[near].mean(1)
    P = mean(np.full((K, M), .08 * rate)); turn = np.arccos(np.clip((np.einsum("kbxy,kbxy->kb", P[b], P[a]) - 1) / 2, -1, 1)) / gap[:, None]; return mean((least + (most - least) / (1 + v[:, None] / still) / (1 + (turn / own) ** 2)) * rate)


def fit(job, cloth, world, Y, body, loop, tick, start=None, active=None, sweeps=(5, 2, 1, 1, 1)):
    """world: garment bones [K, J, 10] at the keys, Y: points [K, V, 3], body: character points [K, B, 3], all UE space. A loop is given without its repeated last key.
    start: rotations of an earlier solve, only refined. -> rotations [K, active, 3, 3], rig"""
    g = job.garment; F = len(Y); rig = Rig(g, world, job.loose, cloth.moving, cloth.use, active); v = rig.v; a = area(g.p, g.tri); mass = a[v] / a[v].sum(); loc = -np.ones(len(g.p), int); loc[v] = np.arange(len(v))
    I = np.repeat(np.arange(len(v))[:, None], 3, 1); w = np.tile([1.0, 0, 0], (len(v), 1)); ft = loc[g.tri]; ft = ft[(ft >= 0).all(1)]; I = np.r_[I, ft]; w = np.r_[w, np.full((len(ft), 3), 1 / 3)]; t = cloth.bsel[cloth.bt]; sel = cloth.bsel; mp_ = -np.ones(len(job.body.p), int); mp_[sel] = np.arange(len(sel))
    query = (body[:, sel].astype(np.float32), mp_[t][:, ::-1], I, w, job.set["clearance"])        # mirrored space: the triangles turn round so that they still point outwards
    R = np.zeros((F,) + rig.Rrest.shape); C = np.zeros(F); P = Helpers.get(); n = P.split; A = cloth.areas; sweeps = [(A.bones("smooth", job.set["smooth"])[rig.active] if A.has("smooth") else job.set["smooth"]) * x for x in sweeps]          # an area can have its own, bone by bone
    steps = F * (5 if start is None else 0) + F * len(sweeps); done = 0
    P.solves += 1; shared = os.path.join(job.path, "solve_%03d.tmp" % P.solves)
    with open(shared, "wb") as h: pickle.dump((rig, Y[:, v], mass, query), h, pickle.HIGHEST_PROTOCOL)
    each = lambda fn, work: P.each(shared, fn, work, lambda: tick(done / steps))
    try:
        if start is not None: R[:] = start
        for f, r, c in each(_alone, range(F)) if start is None else (): R[f], C[f] = r, c; done += 1; tick(done / steps)
        L = max(1, -(-F // n))
        for sg, off in ((1, 0), (-1, 0), (1, L // 2), (-1, L // 2)) if start is None else ():
            jobs = []
            for s0 in range(0, F, L):
                fs = [sg * (off + s0 + k) for k in range(L + 1)]
                if loop: fs = [x % F for x in fs]
                else: fs = [x if sg > 0 else x + F - 1 for x in fs]; fs = [x for x in fs if 0 <= x < F]
                if len(fs) > 1: jobs.append((fs, R[fs], C[fs]))
            for res in each(_chain, jobs):
                for f, r, c in res:
                    if c < C[f]: R[f], C[f] = r, c
            done += F; tick(done / steps)
        def nb(f): return ((f - 1) % F, (f + 1) % F) if loop else (1, 1) if f == 0 else (F - 2, F - 2) if f == F - 1 else (f - 1, f + 1)
        for sm in sweeps:                                                   # strong first (removes flips), then relaxed
            for half in (range(0, F, 2), range(1, F, 2)):
                for f, r in each(_smooth, [(f, R[f], R[nb(f)[0]], R[nb(f)[1]], sm) for f in half]): R[f] = r; done += 1; tick(done / steps)
    finally: os.remove(shared)
    assert np.abs(R @ np.swapaxes(R, -1, -2) - np.eye(3)).max() < 1e-9, "rotations are not pure"
    return R, rig
