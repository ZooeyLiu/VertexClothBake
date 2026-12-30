"""One new set of skin weights for all actions of a bake, so that the bones can follow the cloth.

The authored weights tie a waistband or a cuff half to the body; no rotation of the garment bones can take such a point to where the cloth is. Here the bones stand
still and every simulated point gets the weights (at most 4 bones, not negative, sum 1) that come closest to the cloth over all keys of all actions, pulled towards
its old weights and towards its neighbours. Points on the same simulated spot (both layers of a double sheet, UV seams) share one set, otherwise the layers cross.
Bones, bone positions and everything that is not simulated stay as they are."""
import numpy as np
from vcb_weld import edge_counts

KEEP, EVEN, SWEEPS, NEAR, LIMIT = .5, 3.0, 8, 9, 4


def candidates(job, cloth, W0):
    """Bones a spot may use: the nearest solved garment bones, and the character's bones used around it together with their children."""
    g = job.garment; J = len(g.bones); head = g.refw[:, 4:7]; allown = np.where(job.loose & (W0[cloth.moving].sum(0) > .05))[0]; tail = head.copy()
    for j in allown:
        c = [i for i in range(J) if g.parent[i] == j]
        if c: tail[j] = head[c].mean(0)
        elif g.parent[j] >= 0: d = head[j] - head[g.parent[j]]; tail[j] = head[j] + d
    skin = job.body.W.sum(0); shared = np.array([job.link[j] >= 0 and skin[job.link[j]] > .5 for j in range(J)]); p = g.p; used = (W0 > .01) & shared; out = []
    kids = [[i for i in range(J) if g.parent[i] == j and shared[i]] for j in range(J)]; part = cloth.pc[cloth.V]; per = {k: (np.array([j for j in allown if W0[cloth.moving & (cloth.pc == k)][:, j].sum() > .05], int), p[cloth.V[part == k]], used[cloth.V[part == k]]) for k in np.unique(part)}
    for n, vs in cloth.spots:
        own, pos, uv = per[cloth.pc[vs[0]]]                                    # a separate piece keeps to its own bones
        q = p[vs].mean(0); ab = tail[own] - head[own]; h = np.clip(((q - head[own]) * ab).sum(1) / np.maximum((ab ** 2).sum(1), 1e-9), 0, 1); near = own[np.argsort(np.linalg.norm(head[own] + h[:, None] * ab - q, axis=1))[:NEAR]]
        a = set(np.where(uv[np.linalg.norm(pos - q, axis=1) < 12].any(0))[0].tolist()); a |= {k for j in list(a) for k in kids[j] if np.linalg.norm(head[k] - q) < 30}; out.append(np.array(sorted(a | set(near.tolist())), int))
    return out


def spots(cloth):
    """(node, garment points) of every spot whose points are all simulated."""
    o = []
    for n in np.where(cloth.dyn)[0]: vs = np.where(cloth.node == n)[0]; o.append((int(n), vs))
    return o


def quantise(w):
    """UE stores 8 bit weights: round here, so that what is solved and checked is what gets written."""
    q = np.floor(w * 255 + .5).astype(int); q[np.arange(len(q)), w.argmax(1)] += 255 - q.sum(1); return q / 255.0


def reweight(job, cloth, W0, clips):
    """clips: list of (bone matrices [K, J, 3, 4], cloth points [K, V, 3]) in UE space. -> new weights for all garment points."""
    g = job.garment; J = len(g.bones); W = g.W; x1 = np.concatenate([g.p, np.ones((len(g.p), 1))], 1); inv = np.concatenate([g.inv, np.tile([[[0, 0, 0, 1.]]], (J, 1, 1))], 1); L = np.einsum("jab,vb->vja", inv, x1); S = cloth.spots; C = cloth.cand
    at = {n: k for k, (n, _) in enumerate(S)}; N = [set() for _ in range(cloth.n)]
    for a, b in edge_counts(cloth.nt)[0]: N[a].add(int(b)); N[b].add(int(a))
    now = np.stack([np.bincount(cloth.node[cloth.V], W[cloth.V][:, j], cloth.n) for j in range(J)], 1) / cloth.count; old = np.stack([np.bincount(cloth.node[cloth.V], W0[cloth.V][:, j], cloth.n) for j in range(J)], 1) / cloth.count; A = []
    flat = [(len(M), M.transpose(1, 0, 2, 3).reshape(J, -1, 4), Y.transpose(1, 0, 2).reshape(Y.shape[1], -1)) for M, Y in clips]          # by bone and by point, all keys in a row
    for k, (n, vs) in enumerate(S):
        c = C[k]; a = np.zeros((len(c),) * 2)
        for F, M, Y in flat:
            B = M[c]
            for u in vs: X = (B @ L[u, c][..., None])[..., 0] - Y[u]; a += X @ X.T / F / len(vs) / len(clips)
        A.append(a)
    for s in range(SWEEPS):
        for k, (n, vs) in enumerate(S):
            c = C[k]; K = A[k] + (KEEP + EVEN) * np.eye(len(c)); mean = now[sorted(N[n])].mean(0)[c] if N[n] else old[n][c]; y = KEEP * old[n][c] + EVEN * mean; i = list(range(len(c)))

            def sol(i): Z = np.zeros((len(i) + 1,) * 2); Z[:-1, :-1] = K[np.ix_(i, i)]; Z[-1, :-1] = Z[:-1, -1] = 1; return np.linalg.solve(Z, np.r_[y[i], 1.0])[:-1]
            z = sol(i)
            while z.min() < 0 or len(i) > LIMIT: i.pop(int(z.argmin())); z = sol(i)
            now[n] = 0; now[n, c[i]] = z
    out = W.copy(); dyn = np.array([n for n, _ in S]); now[dyn] = quantise(now[dyn])
    for n, vs in S: out[vs] = now[n]
    return out
