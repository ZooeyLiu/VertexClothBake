"""Garments are often modelled with an inner and an outer face a few millimetres apart. Both are simulated as one sheet and rebuilt afterwards."""
import numpy as np


def vnormals(p, t):
    n = np.zeros_like(p); f = np.cross(p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]])
    for k in range(3): np.add.at(n, t[:, k], f)
    return n / (np.linalg.norm(n, axis=1, keepdims=True) + 1e-12)


def edge_counts(t):
    e = np.sort(np.concatenate([t[:, [0, 1]], t[:, [1, 2]], t[:, [2, 0]]]), axis=1); return np.unique(e, axis=0, return_counts=True)


def crossings(p, e, t):
    """Edges of a sheet that go through a triangle of the same sheet -> edge numbers, triangle numbers."""
    a, b, q = p[e[:, 0]], p[e[:, 1]], p[t]; elo, ehi, tlo, thi = np.minimum(a, b), np.maximum(a, b), q.min(1), q.max(1); I, F = [], []
    for s in range(0, len(e), 400): i, f = np.where(((elo[s:s + 400, None] <= thi[None]) & (ehi[s:s + 400, None] >= tlo[None])).all(2)); I.append(i + s); F.append(f)
    I, F = np.concatenate(I), np.concatenate(F); k = ~(e[I][:, :, None] == t[F][:, None]).any((1, 2)); I, F = I[k], F[k]; q = q[F]; n = np.cross(q[:, 1] - q[:, 0], q[:, 2] - q[:, 0]); da, db = np.einsum("ij,ij->i", a[I] - q[:, 0], n), np.einsum("ij,ij->i", b[I] - q[:, 0], n)
    k = da * db < 0; I, F, q, n, da, db = I[k], F[k], q[k], n[k], da[k], db[k]; x = a[I] + (b[I] - a[I]) * (da / (da - db))[:, None]; k = np.all([np.einsum("ij,ij->i", np.cross(q[:, (j + 1) % 3] - q[:, j], x - q[:, j]), n) >= 0 for j in range(3)], axis=0); return I[k], F[k]


def close_pairs(p, gap, block=1500):
    """All i < j closer than gap, block by block so that a dense garment does not fill the memory."""
    I, J, D = [], [], []
    for a in range(0, len(p), block):
        d = np.linalg.norm(p[a:a + block, None] - p[None], axis=2); i, j = np.where(d < gap); k = i + a < j; I.append(i[k] + a); J.append(j[k]); D.append(d[i[k], j[k]])
    return np.concatenate(I), np.concatenate(J), np.concatenate(D)


def pieces(pos, tris):
    """Number of the connected piece for every point; points at the same place count as connected."""
    _, w = np.unique(np.round(pos, 4), axis=0, return_inverse=True); w = w.reshape(-1); g = np.arange(w.max() + 1)

    def f(x):
        while g[x] != x: g[x] = g[g[x]]; x = g[x]
        return x
    for a, b, c in w[tris]: g[f(a)] = f(b); g[f(b)] = f(c)
    return np.unique([f(x) for x in w], return_inverse=True)[1].reshape(-1)


def match(pos, T, n, a, b, d):
    """Partner of every point on the other face of the same sheet (-1 = none). a, b, d: candidate pairs with opposite normals and their distance. Two traps where panels lie on each other:
    two panels that face each other have air between them, not cloth; and the nearest point can belong to the other panel, which shows because the neighbours are paired with something else."""
    partner = -np.ones(len(pos), np.int64)
    if not len(a): return partner
    way = np.einsum("ij,ij->i", pos[b] - pos[a], n[b] - n[a]); near = d > 1e-3; inside_out = (way[near] < 0).mean() > .8 and len(np.unique(np.r_[a, b])) > .5 * len(np.unique(T)) if near.any() else False
    k = way <= 0 if inside_out else way >= 0; k |= ~near; a, b, d = a[k], b[k], d[k]; E, _ = edge_counts(T); nb = [set() for _ in pos]; o = np.argsort(d, kind="stable"); a, b = a[o].tolist(), b[o].tolist(); wrong = set()
    for i, j in E.tolist(): nb[i].add(j); nb[j].add(i)
    around = {j: {j} | nb[j] | set().union(*[nb[x] for x in nb[j]]) for j in set(a) | set(b)}

    def agree(i, j):                                                     # share of the paired neighbours of i whose partner lies within two rings of j
        q = [partner[x] in around[j] for x in nb[i] if partner[x] >= 0]; return sum(q) / len(q) if q else 1.0
    for turn in range(20):
        for i, j in zip(a, b):                                           # closest first, every point gets at most one partner
            if partner[i] < 0 and partner[j] < 0 and (i, j) not in wrong: partner[i], partner[j] = j, i
        bad = [(i, j) for i, j in zip(a, b) if partner[i] == j and min(agree(i, j), agree(j, i)) < .5]
        if not bad: break
        for i, j in bad: wrong.add((i, j)); partner[i] = partner[j] = -1
    return partner


SPLIT = .1                                                               # a glued area may have this share of its nodes on edges where one sheet splits in two


def half_glued(node, V, pos, nt, partner):
    """Pairs of points to take apart again. Cloth with two faces glues completely. A flat bag (a stuffed leaf, a tassel) is thin only here and there: glued there, one sheet would split into two and join again,
    with no clear front and back. Such an area stays what it was modelled as, a closed bag. -> mask of the points"""
    E, count = edge_counts(nt); c = int(node.max()) + 1; bad = np.zeros(c, bool); bad[E[count > 2].reshape(-1)] = True; out = np.zeros(len(pos), bool)
    if not bad.any(): return out
    P = V[partner[V] >= 0]; two = np.zeros(c, bool); two[node[P[np.linalg.norm(pos[P] - pos[partner[P]], axis=1) > 1e-3]]] = True; e = E[two[E].all(1)]; g = np.arange(c)

    def f(x):
        while g[x] != x: g[x] = g[g[x]]; x = g[x]
        return x
    for a, b in e.tolist(): g[f(a)] = f(b)
    area = np.array([f(x) for x in range(c)]); size, split = np.bincount(area, two, c), np.bincount(area, two & bad, c); part = two & (split > SPLIT * size)[area]; out[P[part[node[P]]]] = True; return out


def weld(pos, tris, member, max_gap=0.012, opposite=-0.3, group=None):
    """member: points to simulate -> node of every point (-1 outside), triangles of the sheet, info."""
    pos = pos.astype(np.float64); V = np.where(member)[0]; T = tris[member[tris].all(1)]; n = vnormals(pos, T)
    I, J, D = close_pairs(pos[V], max_gap)
    if group is not None: k = group[V[I]] == group[V[J]]; I, J, D = I[k], J[k], D[k]                    # a separate piece is never glued to the cloth beside it
    k = np.einsum("ij,ij->i", n[V[I]], n[V[J]]) <= opposite; partner = match(pos, T, n, V[I[k]], V[J[k]], D[k]); same = D < 1e-3; same = V[I[same]], V[J[same]]; taken = 0
    for turn in range(10):
        node, nt, c = join(pos, T, V, partner, same); apart = half_glued(node, V, pos, nt, partner)
        if not apart.any(): break
        taken += int(apart.sum()); partner[apart] = -1
    return node, nt, {"points": int(len(V)), "nodes": int(c), "paired_points": int((partner[V] >= 0).sum()), "triangles": int(len(nt)), "bag_points": taken}


def join(pos, T, V, partner, same):
    """Glue the partners and the points at the same place -> node of every point, triangles, number of nodes."""
    par = np.arange(len(pos))

    def find(x):
        while par[x] != x: par[x] = par[par[x]]; x = par[x]
        return x
    for a in V:
        if partner[a] > a: par[find(a)] = find(partner[a])
    for a, b in zip(*same): par[find(a)] = find(b)
    while True:                                                          # until no two nodes sit within 1 mm of each other
        uniq, inv = np.unique([find(v) for v in V], return_inverse=True); inv = inv.reshape(-1); node = -np.ones(len(pos), np.int64); node[V] = inv; c = len(uniq); npos = np.zeros((c, 3)); np.add.at(npos, inv, pos[V]); npos /= np.bincount(inv, minlength=c)[:, None]
        a, b, _ = close_pairs(npos, 1e-3)
        if not len(a): break
        for i, j in zip(a, b): par[find(uniq[i])] = find(uniq[j])
    F = node[T]; good = (F[:, 0] != F[:, 1]) & (F[:, 1] != F[:, 2]) & (F[:, 0] != F[:, 2]); F0 = T[good]; F = F[good]
    ep = {}                                                              # split the faces into sheets, keep one sheet per place
    for f, tri in enumerate(F0.tolist()):
        for x, y in ((0, 1), (1, 2), (2, 0)): ep.setdefault((min(tri[x], tri[y]), max(tri[x], tri[y])), []).append(f)
    nb = [[] for _ in F0]; lab = np.zeros(len(F0), bool); sheets = []
    for fs in ep.values():
        for f in fs: nb[f] += [h for h in fs if h != f]
    for f in range(len(F0)):
        if not lab[f]:
            st, mem = [f], []; lab[f] = True
            while st:
                h = st.pop(); mem.append(h)
                for q in nb[h]:
                    if not lab[q]: lab[q] = True; st.append(q)
            sheets.append(mem)
    keep, covered = [], np.zeros(c, bool)
    for mem in sorted(sheets, key=len, reverse=True):
        ns = np.unique(F[mem])
        if covered[ns].mean() < .5: keep += mem; covered[ns] = True
    nt = F[np.sort(np.array(keep, int))]; _, u = np.unique(np.sort(nt, 1), axis=0, return_index=True); nt = nt[np.sort(u)]
    return node, nt, c
