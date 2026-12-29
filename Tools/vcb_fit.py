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
    """active: garment bones to solve. v: points the solve looks at (simulated pieces only)."""

    def __init__(s, g, world, loose, moving, use, active=None):
        J = len(g.bones); s.parent = g.parent; W = g.W; reach = W[moving].sum(0)
        s.active = np.array([i for i in range(J) if loose[i] and reach[i] > .05 and g.parent[i] >= 0], int)            # bones that hold simulated cloth; the others keep their reference pose
        if active is not None: s.active = active
        s.WR, s.Wt, s.M = None, None, matrix(world); s.J = J; anc = np.eye(J, dtype=bool)
        for i, p in enumerate(g.parent):
            if p >= 0: anc[i] |= anc[p]
        s.sub = anc[:, s.active].T.astype(float); s.v = np.where((W[:, s.active].sum(1) > 1e-6) & use)[0]; s.carry = np.where(s.sub.any(0))[0]; s.fixed = np.setdiff1d(np.arange(J), s.carry)
        full = np.zeros((len(g.p), J, 3)); full[:, g.used] = g.loc; s.cl = full[np.ix_(s.v, s.carry)]; s.fl = full[np.ix_(s.v, s.fixed)]; s.cv = W[np.ix_(s.v, s.carry)]; s.fw = W[np.ix_(s.v, s.fixed)]
        s.Rrest = qmat(g.ref[s.active, :4]); s.Lrest = qmat(g.ref[:, :4]); s.tref = g.ref[:, 4:7]; s.trest = s.tref[s.active]; s.order = [int(i) for i in s.carry]; s.k = {int(i): k for k, i in enumerate(s.active)}

    def frame(s, f): s.WR, s.Wt = s.M[f, :, :, :3].copy(), s.M[f, :, :, 3].copy(); s.base = np.einsum("vj,jab,vjb->va", s.fw, s.WR[s.fixed], s.fl, optimize=True) + s.fw @ s.Wt[s.fixed]

    def fk(s, R):
        WR, Wt = s.WR.copy(), s.Wt.copy()
        for i in s.order: p = s.parent[i]; Wt[i] = WR[p] @ s.tref[i] + Wt[p]; WR[i] = WR[p] @ (R[s.k[i]] if i in s.k else s.Lrest[i])
        return WR, Wt

    def skin(s, R, jac=False):
        WR, Wt = s.fk(R); C = (np.swapaxes(np.matmul(np.swapaxes(s.cl, 0, 1), np.swapaxes(WR[s.carry], 1, 2)), 0, 1) + Wt[s.carry]) * s.cv[..., None]; X = s.base + C.sum(1)
        if not jac: return X
        S = s.sub[:, s.carry]; m = np.swapaxes(np.tensordot(C, S, axes=(1, 1)), 1, 2); w = s.cv @ S.T; m -= w[..., None] * Wt[s.active][None]; n, A = len(s.v), len(s.active); D = np.zeros((n, 3, A, 3)); x, y, z = m[..., 0], m[..., 1], m[..., 2]
        D[:, 0, :, 1], D[:, 0, :, 2], D[:, 1, :, 0], D[:, 1, :, 2], D[:, 2, :, 0], D[:, 2, :, 1] = z, -y, -z, x, y, -x; return X, D.reshape(n, 3, -1), WR


def solve(rig, f, Y, mass, R, smooth=0.0, nb=None, body=None, iters=40):
    rig.frame(f); A = len(rig.active); par = rig.parent[rig.active]

    def cost(R):
        X = rig.skin(R); c = mass @ ((Y - X) ** 2).sum(1) + PRIOR * (log(R @ np.swapaxes(rig.Rrest, 1, 2)) ** 2).sum()
        if nb is not None: c += (np.reshape(smooth, (-1, 1)) * log(R @ np.swapaxes(nb, 1, 2)) ** 2).sum() if np.ndim(smooth) else smooth * (log(R @ np.swapaxes(nb, 1, 2)) ** 2).sum()
        if body is not None: q, I, w, cl = body; d, _ = q(np.einsum("sk,ska->sa", w, X[I])); g = np.maximum(0, cl - d); c += CONTACT * ((mass[I] * w).sum(1) * g * g).sum()
        return c
    c0 = cost(R); lam = 1e-6
    for it in range(iters):
        X, D, WR = rig.skin(R, True); e = Y - X; Dw = D.reshape(3 * len(X), -1); mw = np.repeat(mass, 3); H = (Dw.T * mw) @ Dw; g = (Dw.T * mw) @ e.ravel()
        if body is not None:
            q, I, sw, cl = body; d, nr = q(np.einsum("sk,ska->sa", sw, X[I])); gap = np.maximum(0, cl - d); k = gap > 0
            if k.any(): Dn = np.einsum("vai,va->vi", np.einsum("sk,skai->sai", sw[k], D[I[k]]), nr[k]); mc = CONTACT * (mass[I[k]] * sw[k]).sum(1); H += (Dn.T * mc) @ Dn; g += Dn.T @ (mc * gap[k])
        P = np.swapaxes(ortho(WR[par]), 1, 2); i = np.arange(3 * A)          # world increment -> parent frame
        for w, ref in ((PRIOR, rig.Rrest),) + (((smooth, nb),) if nb is not None else ()): w = np.repeat(w, 3) if np.ndim(w) else w; H[i, i] += w; g -= w * np.einsum("kba,kb->ka", P, log(R @ np.swapaxes(ref, 1, 2))).ravel()
        step = np.linalg.solve(H + lam * np.eye(len(H)), g); m = np.linalg.norm(step.reshape(-1, 3), axis=1).max(); step *= min(1, .4 / max(m, 1e-12)); ok = False
        for l in range(8):
            R1 = ortho(exp(np.einsum("kab,kb->ka", P, (step * .5 ** l).reshape(-1, 3))) @ R); c1 = cost(R1)
            if c1 < c0: ok = True; break
        if not ok: break
        done = c0 - c1 < 1e-6 * max(c0, 1e-9); R, c0 = R1, c1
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
        s.n = min(8, max(1, (os.cpu_count() or 4) - 4)); os.environ.update(OPENBLAS_NUM_THREADS="1", MKL_NUM_THREADS="1", OMP_NUM_THREADS="1"); quiet = os.path.join(os.path.dirname(sys.executable), "pythonw.exe")
        mp.set_executable(quiet if os.path.exists(quiet) else sys.executable); s.late = mp.TimeoutError; s.pool = mp.get_context("spawn").Pool(s.n, _mute); s.ids = {p.pid for p in s.pool._pool}; s.solves = 0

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


def fit(job, cloth, world, Y, body, loop, tick, start=None, active=None, sweeps=(5, 2, 1, 1, 1)):
    """world: garment bones [K, J, 10] at the keys, Y: points [K, V, 3], body: character points [K, B, 3], all UE space. A loop is given without its repeated last key.
    start: rotations of an earlier solve, only refined. -> rotations [K, active, 3, 3], rig"""
    g = job.garment; F = len(Y); rig = Rig(g, world, job.loose, cloth.moving, cloth.use, active); v = rig.v; a = area(g.p, g.tri); mass = a[v] / a[v].sum(); loc = -np.ones(len(g.p), int); loc[v] = np.arange(len(v))
    I = np.repeat(np.arange(len(v))[:, None], 3, 1); w = np.tile([1.0, 0, 0], (len(v), 1)); ft = loc[g.tri]; ft = ft[(ft >= 0).all(1)]; I = np.r_[I, ft]; w = np.r_[w, np.full((len(ft), 3), 1 / 3)]; t = cloth.bsel[cloth.bt]; sel = cloth.bsel; mp_ = -np.ones(len(job.body.p), int); mp_[sel] = np.arange(len(sel))
    query = (body[:, sel].astype(np.float32), mp_[t][:, ::-1], I, w, job.set["clearance"])        # mirrored space: the triangles turn round so that they still point outwards
    R = np.zeros((F,) + rig.Rrest.shape); C = np.zeros(F); P = Helpers.get(); n = P.n; A = cloth.areas; sweeps = [(A.bones("smooth", job.set["smooth"])[rig.active] if A.has("smooth") else job.set["smooth"]) * x for x in sweeps]          # an area can have its own, bone by bone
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
