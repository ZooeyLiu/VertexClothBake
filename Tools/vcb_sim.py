"""Cloth simulation of the garment (Newton VBD). The whole garment is one cloth with one material; what is fixed and what is free comes from the skin weights.

free = share of the weights on bones the character does not have. Below 'fixed_below' a point simply follows the body, above it is simulated and still held
towards the body by a spring of strength hold * (1 - free). On top of that it is on a leash: it can leave the place its skin weights give it by slack * free / (1 - free),
so a point that belongs half to the body moves up to 'slack', a nearly fixed one hardly at all and a fully free one without limit. 
A separate mesh piece without any fixed point (a ribbon) would fall off. It hangs on its bone chains instead: a chain of one or two bones is a band lying on the body and
is fixed as a whole; a longer one is a tail: its first bone is 'float_root' free, the second 'float_next', everything further down has no hold.
Such a piece gets 'float_drag' times the air drag, otherwise swinging arms whip the tails about. With 'floating' off such a piece is left out and just follows the body.
"""
import heapq, time
import numpy as np
import warp as wp
import newton
from vcb_weld import close_pairs, edge_counts, pieces, vnormals, weld
from vcb_io import BakeError
from vcb_regions import Regions, across

QUALITY = {"preview": dict(iterations=8, sub=(10, 30), mm=2.0, mm_far=6.0), "standard": dict(iterations=12, sub=(25, 80), mm=1.0, mm_far=3.0), "fine": dict(iterations=16, sub=(40, 120), mm=.7, mm_far=2.0)}
TRI_KD, EDGE_KD, CONTACT_KE, CONTACT_KD, PUSH, LEASH_KE, REST_NEAR, SWING, CURL, LOST, PULL, HEAL, LIFT, STUCK, CAUGHT, FLOAT = 1e-2, 1e-4, 1e4, 1e-2, .015, 2e3, 1.5, 90., 24., .03, 80., .5, .03, .05, .12, .25
BAG, STUFF_KE, STUFF_KD, ABOVE, BAG_STANDS = .03, 1e3, .2, .10, .30                          # a bag thinner than this is stuffed: metres, N/m, N s/m; an arm starts this much higher than the cloth it goes through
BAG_BEND = 10.                                                                       # times as stiff against bending as the rest of the cloth
MOVED = .05                                                                          # metres the body has to move to take a second off the wait of a knot (garments with thin bags or stiff sleeves above hanging cloth)


@wp.kernel
def catmull(p0: wp.array[wp.vec3], p1: wp.array[wp.vec3], p2: wp.array[wp.vec3], p3: wp.array[wp.vec3], t: float, out: wp.array[wp.vec3]):
    i = wp.tid(); a, b, c, d = p0[i], p1[i], p2[i], p3[i]
    out[i] = 0.5 * (2.0 * b + (c - a) * t + (2.0 * a - 5.0 * b + 4.0 * c - d) * (t * t) + (3.0 * b - a - 3.0 * c + d) * (t * t * t))


@wp.kernel
def push_out(mesh: wp.uint64, pts: wp.array[wp.vec3], ids: wp.array[wp.int32], offset: float):
    i = ids[wp.tid()]; q = wp.mesh_query_point_sign_normal(mesh, pts[i], 0.12)
    if q.result:
        cp = wp.mesh_eval_position(mesh, q.face, q.u, q.v); d = pts[i] - cp; L = wp.length(d)
        if q.sign < 0.0: pts[i] = cp + wp.mesh_eval_face_normal(mesh, q.face) * offset
        elif L < offset and L > 1.0e-7: pts[i] = cp + d / L * offset


@wp.kernel
def push_count(mesh: wp.uint64, pts: wp.array[wp.vec3], ids: wp.array[wp.int32], max_depth: float, offset: float, lost: wp.array[wp.int32], n: wp.array[int], deep: wp.array[float], limb: wp.array[wp.int32], skin: wp.array2d[wp.int32]):
    """lost: 1 = on its way back, nothing stops it (a sleeve is still stopped by its own limb); 2 = back, comes out of the body from any depth and is an ordinary point again."""
    i = ids[wp.tid()]
    if lost[i] == 1:
        if limb[i] < 0: return
        w = wp.mesh_query_point_sign_normal(mesh, pts[i], max_depth); g = lost.shape[0]
        if not w.result or not one_limb(limb, i, g + skin[w.face, 0], g + skin[w.face, 1], g + skin[w.face, 2]): return
    q = wp.mesh_query_point_sign_normal(mesh, pts[i], wp.where(lost[i] == 2, 0.12, max_depth)); back = lost[i] == 2; lost[i] = wp.where(lost[i] == 3, 3, 0)
    if q.result and q.sign < 0.0 and back: pts[i] = wp.mesh_eval_position(mesh, q.face, q.u, q.v) + wp.mesh_eval_face_normal(mesh, q.face) * offset
    elif q.result and q.sign < 0.0:
        cp = wp.mesh_eval_position(mesh, q.face, q.u, q.v); wp.atomic_add(n, 0, 1); wp.atomic_max(deep, 0, wp.length(pts[i] - cp)); pts[i] = cp + wp.mesh_eval_face_normal(mesh, q.face) * offset


@wp.kernel
def skin_in_front(mesh: wp.uint64, pts: wp.array[wp.vec3], tri: wp.array2d[wp.int32], hangs: wp.array[wp.int32], lost: wp.array[wp.int32], max_depth: float, offset: float, skin: wp.array2d[wp.int32], skin_speed: wp.array[float], speed: wp.array[float], dt: float, move: wp.array[wp.vec3], n: wp.array[float]):
    """A cloth face with all its corners outside the body can still have skin in front of its middle or of a side, and contact then holds it on the wrong side. Its corners are lifted until the skin is covered.
    Hanging cloth only: in the bend of an arm the layers of a sleeve would be pushed into each other.
    Hardly faster than the skin there or the place of the cloth moves: while a body kneels or sits still, contact and lifting would push the cloth to and fro for ever."""
    f = wp.tid(); v = wp.vec3i(tri[f, 0], tri[f, 1], tri[f, 2])
    for k in range(4):
        x, all = wp.vec3(0.0), int(0); m = wp.where(k == 3, 3, 2)
        for j in range(m): i = v[(k + j) % 3]; x += pts[i] / float(m); all += wp.where(hangs[i] == 1 and lost[i] == 0, 1, 0)
        if all < m: continue
        q = wp.mesh_query_point_sign_normal(mesh, x, max_depth)
        if not q.result or q.sign >= 0.0: continue
        d = wp.mesh_eval_position(mesh, q.face, q.u, q.v) + wp.mesh_eval_face_normal(mesh, q.face) * offset - x
        fast = wp.max(skin_speed[skin[q.face, 0]], wp.max(skin_speed[skin[q.face, 1]], skin_speed[skin[q.face, 2]]))
        for j in range(m): fast = wp.max(fast, speed[v[(k + j) % 3]])
        d = d * wp.min(1.0, (LIFT + fast) * dt / wp.max(wp.length(d), 1.0e-9))
        for j in range(m): i = v[(k + j) % 3]; wp.atomic_add(move, i, d); wp.atomic_add(n, i, 1.0)


@wp.kernel
def pace(place: wp.array[wp.vec3], before: wp.array[wp.vec3], dt: float, speed: wp.array[float]):
    """How fast the place of a point moves (m/s); it forgets within about a tenth of a second."""
    i = wp.tid(); speed[i] = wp.max(wp.length(place[i] - before[i]) / dt, speed[i] * (1.0 - 8.0 * dt))


@wp.kernel
def lift(move: wp.array[wp.vec3], n: wp.array[float], pts: wp.array[wp.vec3]):
    i = wp.tid()
    if n[i] > 0.0: pts[i] = pts[i] + move[i] / n[i]


@wp.kernel
def ground(pts: wp.array[wp.vec3], before: wp.array[wp.vec3], qd: wp.array[wp.vec3], ids: wp.array[wp.int32], z: float, shift: wp.vec3, frame_v: wp.vec3, mu: float):
    """Cloth does not sink into the floor; what lies on it is slowed down by friction. shift: how far the moving origin went in this step."""
    i = ids[wp.tid()]; p = pts[i]
    if p[2] >= z: return
    d = p + shift - before[i]; k = 1.0 - wp.min(1.0, mu * (z - p[2]) / wp.max(wp.sqrt(d[0] * d[0] + d[1] * d[1]), 1.0e-9)); pts[i] = wp.vec3(before[i][0] - shift[0] + d[0] * k, before[i][1] - shift[1] + d[1] * k, z)
    v = qd[i] + frame_v; qd[i] = wp.vec3(v[0] * k, v[1] * k, wp.max(v[2], 0.0)) - frame_v


@wp.kernel
def air_drag(qd: wp.array[wp.vec3], mass: wp.array[float], frame_v: wp.vec3, k: wp.array[float], wind: wp.vec3, f: wp.array[wp.vec3]):
    i = wp.tid(); f[i] = -k[i] * mass[i] * (qd[i] + frame_v - wind)


@wp.kernel
def leash(q: wp.array[wp.vec3], target: wp.array[wp.vec3], ids: wp.array[wp.int32], ghost: int, hold: wp.array[float], reach: wp.array[float], ke: wp.array[float], lost: wp.array[wp.int32], off: wp.array[float], far: wp.array[float], loose: wp.array[wp.int32], dt: float, late: wp.array[float]):
    """lost: 1 = far from its place, touches nothing until it is back. 3 = cloth that does not hang freely (a sleeve, a ribbon) and is caught: other cloth lets it go, the body only when it is caught worse than that.
    late: for how long it has been too far away. Cloth that is thrown about is too far away for a moment only, cloth that is caught stays there."""
    k = wp.tid(); d = wp.length(q[ids[k]] - target[ghost + k]); off[ids[k]] = d / wp.max(reach[k], 1.0e-4); ke[k] = hold[k] + LEASH_KE * wp.max(0.0, 1.0 - reach[k] / wp.max(d, 1.0e-6))
    late[k] = wp.where(d > far[k], late[k] + dt, wp.max(0.0, late[k] - 4.0 * dt))
    if loose[ids[k]] == 1 and d > far[k]: lost[ids[k]] = 1
    elif d > far[k] + STUCK and late[k] > 2.0 * CAUGHT: lost[ids[k]] = 1
    elif d > far[k] and late[k] > CAUGHT and lost[ids[k]] != 1: lost[ids[k]] = 3
    elif d <= reach[k] + 0.5 * LOST and lost[ids[k]] == 1: lost[ids[k]] = 2
    elif d <= reach[k] + 0.5 * LOST and lost[ids[k]] == 3: lost[ids[k]] = 0


@wp.func
def gone(x: int): return wp.where(x == 1 or x == 2, 1, 0)


@wp.func
def one_limb(limb: wp.array[wp.int32], a: int, b: int, c: int, d: int): return limb[a] >= 0 and limb[a] == limb[b] and limb[a] == limb[c] and limb[a] == limb[d]


@wp.kernel
def let_go_points(pairs: wp.array[wp.int32], tri: wp.array2d[wp.int32], lost: wp.array[wp.int32], limb: wp.array[wp.int32]):
    """A point far beyond its leash is where cloth cannot be: it has turned over or slipped behind something that now blocks the way back. Until it is back it touches nothing.
    Only a sleeve and the limb it is worn on (limb) never let each other go: a hand that has slipped through a sleeve would stay there."""
    i = wp.tid(); v, f = pairs[2 * i], pairs[2 * i + 1]; n = lost.shape[0]
    if v < 0 or f < 0: return
    m, caught, cloth = int(0), int(0), v < n and tri[f, 0] < n
    if not cloth and one_limb(limb, v, tri[f, 0], tri[f, 1], tri[f, 2]): return
    if v < n: m += gone(lost[v]); caught += lost[v]
    for j in range(3):
        if tri[f, j] < n: m += gone(lost[tri[f, j]]); caught += lost[tri[f, j]]
    if m > 0 or (cloth and caught > 0): pairs[2 * i + 1] = -1


@wp.kernel
def let_go_edges(pairs: wp.array[wp.int32], edge: wp.array2d[wp.int32], lost: wp.array[wp.int32], limb: wp.array[wp.int32]):
    i = wp.tid(); a, b = pairs[2 * i], pairs[2 * i + 1]; n = lost.shape[0]
    if a < 0 or b < 0: return
    m, caught, cloth = int(0), int(0), edge[a, 2] < n and edge[b, 2] < n
    if not cloth and one_limb(limb, edge[a, 2], edge[a, 3], edge[b, 2], edge[b, 3]): return
    for j in range(2, 4):
        if edge[a, j] < n: m += gone(lost[edge[a, j]]); caught += lost[edge[a, j]]
        if edge[b, j] < n: m += gone(lost[edge[b, j]]); caught += lost[edge[b, j]]
    if m > 0 or (cloth and caught > 0): pairs[2 * i + 1] = -1


@wp.func
def from_above(upper: wp.array[wp.int32], a: int, b: int):
    """upper: 1 = an arm, or a sleeve that only follows it; 2 = cloth that hangs from further down. These two do not stop each other."""
    return (upper[a] == 1 and upper[b] == 2) or (upper[a] == 2 and upper[b] == 1)


@wp.func
def two_walls(p: wp.vec3, n: wp.vec3, q: wp.vec3, m: wp.vec3, thick: float):
    """Two faces of the same thin bag: they look away from each other and the way from one to the other leads through its inside."""
    d = q - p; return wp.dot(n, m) < -0.2 and wp.length(d) < thick and wp.dot(d, n) < 0.0 and wp.dot(d, m) > 0.0


@wp.func
def walls_point(rest: wp.array[wp.vec3], normal: wp.array[wp.vec3], piece: wp.array[wp.int32], v: int, i: int, j: int, k: int, thick: float):
    if piece[v] != piece[i]: return False
    p, a, b, c = rest[v], rest[i], rest[j], rest[k]; m = wp.normalize(wp.cross(b - a, c - a)); q = (a + b + c) / 3.0; u = q
    for h in range(6):
        if h == 0: u = a
        elif h == 1: u = b
        elif h == 2: u = c
        elif h == 3: u = (a + b) * 0.5
        elif h == 4: u = (b + c) * 0.5
        else: u = (c + a) * 0.5
        if wp.length_sq(u - p) < wp.length_sq(q - p): q = u
    return two_walls(p, normal[v], q, m, thick)


@wp.kernel
def pass_points(pairs: wp.array[wp.int32], tri: wp.array2d[wp.int32], upper: wp.array[wp.int32], rest: wp.array[wp.vec3], normal: wp.array[wp.vec3], piece: wp.array[wp.int32], thick: float):
    """What does not stop cloth: arms go right through a skirt in most actions, and the skirt, held at the waist, cannot get out of their way (pushed out, let go, back inside the arm, pushed out again: it would shake for ever);
    and the two faces of a bag are held apart by its stuffing."""
    w = wp.tid(); v, f = pairs[2 * w], pairs[2 * w + 1]; n = rest.shape[0]
    if v < 0 or f < 0: return
    i, j, k = tri[f, 0], tri[f, 1], tri[f, 2]
    if from_above(upper, v, i) or from_above(upper, v, j) or from_above(upper, v, k): pairs[2 * w + 1] = -1; return
    if thick > 0.0 and v < n and i < n and walls_point(rest, normal, piece, v, i, j, k, thick): pairs[2 * w + 1] = -1


@wp.kernel
def pass_edges(pairs: wp.array[wp.int32], edge: wp.array2d[wp.int32], upper: wp.array[wp.int32], rest: wp.array[wp.vec3], normal: wp.array[wp.vec3], piece: wp.array[wp.int32], thick: float):
    w = wp.tid(); e, f = pairs[2 * w], pairs[2 * w + 1]; n = rest.shape[0]
    if e < 0 or f < 0: return
    a, b, c, d = edge[e, 2], edge[e, 3], edge[f, 2], edge[f, 3]
    if from_above(upper, a, c) or from_above(upper, a, d) or from_above(upper, b, c) or from_above(upper, b, d): pairs[2 * w + 1] = -1; return
    if thick <= 0.0 or a >= n or c >= n: return
    if piece[a] != piece[c]: return
    s = wp.closest_point_edge_edge(rest[a], rest[b], rest[c], rest[d], 1.0e-6); p, q = rest[a] + (rest[b] - rest[a]) * s[0], rest[c] + (rest[d] - rest[c]) * s[1]
    if two_walls(p, wp.normalize(normal[a] + normal[b]), q, wp.normalize(normal[c] + normal[d]), thick): pairs[2 * w + 1] = -1


@wp.kernel
def real_crossings(raw: wp.array[wp.vec2i], n: wp.array[int], edge: wp.array2d[wp.int32], tri: wp.array2d[wp.int32], upper: wp.array[wp.int32], rest: wp.array[wp.vec3], normal: wp.array[wp.vec3], piece: wp.array[wp.int32], thick: float, out: wp.array[wp.vec2i], m: wp.array[int]):
    """Crossings without those of cloth that does not stop each other."""
    w = wp.tid()
    if w >= n[0]: return
    e, f = raw[w][0], raw[w][1]; a, b, i, j, k = edge[e, 2], edge[e, 3], tri[f, 0], tri[f, 1], tri[f, 2]
    for h in range(2):
        x = wp.where(h == 0, a, b)
        if from_above(upper, x, i) or from_above(upper, x, j) or from_above(upper, x, k): return
        if thick > 0.0 and walls_point(rest, normal, piece, x, i, j, k, thick): return
    c = wp.atomic_add(m, 0, 1); out[c] = raw[w]


@wp.kernel
def between(q: wp.array[wp.vec3], own: wp.array[wp.vec3], skin: wp.array[wp.vec3], ids: wp.array[wp.int32], ghost: int, out: wp.array[wp.vec3]):
    """The leash of a point ends at the nearest place between where its bones and where the skin beside it would take it."""
    k = wp.tid(); a, d = own[ghost + k], skin[k] - own[ghost + k]; out[ghost + k] = a + d * wp.clamp(wp.dot(q[ids[k]] - a, d) / wp.max(wp.dot(d, d), 1.0e-9), 0.0, 1.0)


@wp.kernel
def keep_side(q: wp.array[wp.vec3], edge: wp.array2d[wp.int32], flat: wp.array[float], side: wp.array[wp.int32], fold: wp.array[float], rest: wp.array[float]):
    """The solver measures a fold between -180 and 180 degrees. One that is pressed a little further jumps to the other end of that range, and the bending force that should open it presses it shut for good.
    So a sharp fold remembers from which side it came and always opens the way it closed."""
    i = wp.tid(); a, b, c, d = edge[i, 0], edge[i, 1], edge[i, 2], edge[i, 3]
    if a < 0 or b < 0: return
    n, m, e = wp.normalize(wp.cross(q[c] - q[a], q[d] - q[a])), wp.normalize(wp.cross(q[d] - q[b], q[c] - q[b])), wp.normalize(q[d] - q[c]); t = wp.atan2(wp.dot(wp.cross(n, m), e), wp.dot(n, m)); x = t - flat[i]
    if x > wp.pi: x -= 2.0 * wp.pi
    elif x < -wp.pi: x += 2.0 * wp.pi
    if wp.abs(x) < 0.5 * wp.pi: side[i] = 0
    elif side[i] == 0: side[i] = wp.where(x > 0.0, 1, -1)
    elif x * float(side[i]) < 0.0: x += 2.0 * wp.pi * float(side[i])
    fold[i] = x; rest[i] = t - x


@wp.func
def goes_through(p: wp.vec3, r: wp.vec3, a: wp.vec3, b: wp.vec3, c: wp.vec3):
    m = wp.cross(b - a, c - a); da, db = wp.dot(p - a, m), wp.dot(r - a, m)
    if da * db >= 0.0: return False
    x = p + (r - p) * (da / (da - db)); return wp.dot(wp.cross(b - a, x - a), m) >= 0.0 and wp.dot(wp.cross(c - b, x - b), m) >= 0.0 and wp.dot(wp.cross(a - c, x - c), m) >= 0.0


@wp.func
def apart(p: wp.vec3, r: wp.vec3, a: wp.vec3, b: wp.vec3, c: wp.vec3):
    """Distance between an edge and a triangle."""
    if goes_through(p, r, a, b, c): return 0.0
    n = wp.normalize(wp.cross(b - a, c - a)); d = wp.min(wp.closest_point_edge_edge(p, r, a, b, 1.0e-6)[2], wp.min(wp.closest_point_edge_edge(p, r, b, c, 1.0e-6)[2], wp.closest_point_edge_edge(p, r, c, a, 1.0e-6)[2]))
    for h in range(2):
        x = wp.where(h == 0, p, r); z = wp.dot(x - a, n); y = x - n * z
        if wp.dot(wp.cross(b - a, y - a), n) >= 0.0 and wp.dot(wp.cross(c - b, y - b), n) >= 0.0 and wp.dot(wp.cross(a - c, y - c), n) >= 0.0: d = wp.min(d, wp.abs(z))
    return d


@wp.kernel
def find_crossings(mesh: wp.uint64, q: wp.array[wp.vec3], edge: wp.array2d[wp.int32], tri: wp.array2d[wp.int32], dyn: wp.array[wp.int32], rest: wp.array[wp.vec3], near: float, out: wp.array[wp.vec2i], n: wp.array[int]):
    """Edges of the sheet that go through one of its triangles. Layers that touch in the rest shape are meant to be like that and do not count."""
    e = wp.tid(); a, b = edge[e, 2], edge[e, 3]; p, r = q[a], q[b]; s = wp.mesh_query_aabb(mesh, wp.min(p, r), wp.max(p, r)); f = int(0)
    while wp.mesh_query_aabb_next(s, f):
        i, j, k = tri[f, 0], tri[f, 1], tri[f, 2]
        if a == i or a == j or a == k or b == i or b == j or b == k or dyn[a] + dyn[b] + dyn[i] + dyn[j] + dyn[k] == 0: continue
        if not goes_through(p, r, q[i], q[j], q[k]) or apart(rest[a], rest[b], rest[i], rest[j], rest[k]) < near: continue
        c = wp.atomic_add(n, 0, 1)
        if c < out.shape[0]: out[c] = wp.vec2i(e, f)


@wp.kernel
def free_points(pairs: wp.array[wp.int32], edge: wp.array2d[wp.int32], cross: wp.array[wp.vec2i], n: wp.array[int]):
    """Cloth that already goes through cloth: exactly the two parts concerned stop blocking each other, or they could never get out again."""
    i = wp.tid(); v, f = pairs[2 * i], pairs[2 * i + 1]
    if v < 0 or f < 0: return
    for k in range(wp.min(n[0], cross.shape[0])):
        c = cross[k]
        if c[1] == f and (edge[c[0], 2] == v or edge[c[0], 3] == v): pairs[2 * i + 1] = -1; return


@wp.func
def in_tri(tri: wp.array2d[wp.int32], f: int, v: int): return tri[f, 0] == v or tri[f, 1] == v or tri[f, 2] == v


@wp.kernel
def free_edges(pairs: wp.array[wp.int32], edge: wp.array2d[wp.int32], tri: wp.array2d[wp.int32], cross: wp.array[wp.vec2i], n: wp.array[int]):
    i = wp.tid(); a, b = pairs[2 * i], pairs[2 * i + 1]
    if a < 0 or b < 0: return
    for k in range(wp.min(n[0], cross.shape[0])):
        c = cross[k]
        if (c[0] == a and in_tri(tri, c[1], edge[b, 2]) and in_tri(tri, c[1], edge[b, 3])) or (c[0] == b and in_tri(tri, c[1], edge[a, 2]) and in_tri(tri, c[1], edge[a, 3])): pairs[2 * i + 1] = -1; return


@wp.kernel
def pull_apart(q: wp.array[wp.vec3], edge: wp.array2d[wp.int32], tri: wp.array2d[wp.int32], cross: wp.array[wp.vec2i], n: wp.array[int], mass: wp.array[float], pull: float, tired: wp.array[float], force: wp.array[wp.vec3], cloth: int):
    """The line along which two parts go through each other gets shorter when they move this way (Volino and Magnenat-Thalmann 2006); it needs no memory of which side was the right one."""
    w = wp.tid()
    if w >= n[0] or w >= cross.shape[0]: return
    e, f = cross[w][0], cross[w][1]; a, b, i, j, k = edge[e, 2], edge[e, 3], tri[f, 0], tri[f, 1], tri[f, 2]; m = wp.cross(q[j] - q[i], q[k] - q[i]); da, db = wp.dot(q[a] - q[i], m), wp.dot(q[b] - q[i], m); s = da / (da - db); x = q[a] + (q[b] - q[a]) * s; A = wp.length_sq(m); m = wp.normalize(m); d = wp.normalize(q[b] - q[a]); g = wp.vec3(0.0)
    for h in range(2):
        o = edge[e, h]
        if o < 0: continue
        r = wp.normalize(wp.cross(m, wp.cross(q[b] - q[a], q[o] - q[a]))); y = q[o] - x
        if wp.dot(r, y - d * wp.dot(y, d)) < 0.0: r = -r
        z = wp.dot(d, m); z = wp.where(z < 0.0, wp.min(z, -0.1), wp.max(z, 0.1)); g += r - m * (wp.dot(d, r) / z)
    t = wp.max(wp.max(tired[a], tired[b]), wp.max(tired[i], wp.max(tired[j], tired[k]))); g = g / wp.max(1.0, wp.length(g)) * pull * wp.clamp(2.0 - t, 0.0, 1.0) * 9.81 * wp.where(a < cloth, mass[a] + mass[b], (mass[i] + mass[j] + mass[k]) / 1.5) * 0.5; c = wp.cross(q[j] - q[i], q[k] - q[i]); v = wp.dot(wp.cross(x - q[i], q[k] - q[i]), c) / A; u = wp.dot(wp.cross(q[j] - q[i], x - q[i]), c) / A
    wp.atomic_add(force, a, g * (1.0 - s)); wp.atomic_add(force, b, g * s); wp.atomic_sub(force, i, g * (1.0 - u - v)); wp.atomic_sub(force, j, g * v); wp.atomic_sub(force, k, g * u)


@wp.kernel
def sleeve_through_skin(mesh: wp.uint64, q: wp.array[wp.vec3], edge: wp.array2d[wp.int32], tri: wp.array2d[wp.int32], faces: int, limb: wp.array[wp.int32], dyn: wp.array[wp.int32], out: wp.array[wp.vec2i], n: wp.array[int]):
    """Edges of a sleeve that go through the skin of the limb it is worn on."""
    e = wp.tid(); a, b = edge[e, 2], edge[e, 3]
    if limb[a] < 0 or limb[a] != limb[b] or dyn[a] + dyn[b] == 0: return
    p, r, w = q[a], q[b], wp.vec3(0.005, 0.005, 0.005); s = wp.mesh_query_aabb(mesh, wp.min(p, r) - w, wp.max(p, r) + w); f = int(0)
    while wp.mesh_query_aabb_next(s, f):
        i, j, k = tri[faces + f, 0], tri[faces + f, 1], tri[faces + f, 2]
        if not one_limb(limb, a, i, j, k) or not goes_through(p, r, q[i], q[j], q[k]): continue
        c = wp.atomic_add(n, 0, 1)
        if c < out.shape[0]: out[c] = wp.vec2i(e, faces + f)


@wp.kernel
def skin_through_sleeve(mesh: wp.uint64, q: wp.array[wp.vec3], edge: wp.array2d[wp.int32], which: wp.array[wp.int32], tri: wp.array2d[wp.int32], limb: wp.array[wp.int32], dyn: wp.array[wp.int32], out: wp.array[wp.vec2i], n: wp.array[int]):
    """Edges of the skin of a limb that go through the sleeve worn on it."""
    e = which[wp.tid()]; a, b = edge[e, 2], edge[e, 3]; p, r = q[a], q[b]; s = wp.mesh_query_aabb(mesh, wp.min(p, r), wp.max(p, r)); f = int(0)
    while wp.mesh_query_aabb_next(s, f):
        i, j, k = tri[f, 0], tri[f, 1], tri[f, 2]
        if not one_limb(limb, a, i, j, k) or dyn[i] + dyn[j] + dyn[k] == 0 or not goes_through(p, r, q[i], q[j], q[k]): continue
        c = wp.atomic_add(n, 0, 1)
        if c < out.shape[0]: out[c] = wp.vec2i(e, f)


@wp.kernel
def in_place(ids: wp.array[wp.int32], hangs: wp.array[wp.int32], target: wp.array[wp.vec3], ghost: int, out: wp.array[wp.vec3]):
    """The sheet as it is now, but with the hanging cloth where its bones and the skin beside it would have it."""
    k = wp.tid()
    if hangs[ids[k]] == 1: out[ids[k]] = target[ghost + k]


@wp.kernel
def mark(edge: wp.array2d[wp.int32], tri: wp.array2d[wp.int32], cross: wp.array[wp.vec2i], n: wp.array[int], on: wp.array[wp.int32]):
    w = wp.tid()
    if w >= n[0] or w >= cross.shape[0]: return
    e, f = cross[w][0], cross[w][1]; on[edge[e, 2]] = 1; on[edge[e, 3]] = 1; on[tri[f, 0]] = 1; on[tri[f, 1]] = 1; on[tri[f, 2]] = 1


@wp.kernel
def patience(on: wp.array[wp.int32], place: wp.array[wp.vec3], before: wp.array[wp.vec3], dt: float, tired: wp.array[float]):
    """Parts that cannot be pulled apart would shake for ever while the body stands still. After a second the pull on them fades; it is back as soon as the body beside them moves (5 cm make up for a second) or they are free."""
    i = wp.tid(); tired[i] = wp.clamp(tired[i] + wp.where(on[i] == 1, dt, -0.25 * dt) - wp.length(place[i] - before[i]) / 0.05, 0.0, 2.0); before[i] = place[i]


@wp.kernel
def new_chance(place: wp.array[wp.vec3], before: wp.array[wp.vec3], whole: wp.vec3, per: float, first: float, wait: wp.array[float]):
    """A strip that got into knots again and again while its wearer sat has to wait up to 8 s for the next try, and stands out all that time after the wearer got up. The long wait is there for cloth at rest: every bit of way the body makes shortens it."""
    i = wp.tid(); wait[i] = wp.max(first, wait[i] - wp.length(place[i] - before[i] + whole) / per)


@wp.kernel
def mark_folds(edge: wp.array2d[wp.int32], fold: wp.array[float], hangs: wp.array[wp.int32], undo: wp.array[float], off: wp.array[float], on: wp.array[wp.int32]):
    """Hanging cloth folded back on itself and far from its place: a coarse sheet that is curved can hold such a fold up like an arch. Small folds, as in a frill, are left alone."""
    e = wp.tid(); a, b, c, d = edge[e, 0], edge[e, 1], edge[e, 2], edge[e, 3]
    if a < 0 or b < 0 or hangs[c] + hangs[d] < 2: return
    led = undo[c] > 0.0 or undo[d] > 0.0
    if wp.abs(fold[e]) > wp.where(led, 0.8, 2.1) and (led or wp.max(wp.max(off[a], off[b]), wp.max(off[c], off[d])) > 0.5): on[a] = 1; on[b] = 1; on[c] = 1; on[d] = 1


@wp.kernel
def prop(mesh: wp.uint64, q: wp.array[wp.vec3], hangs: wp.array[wp.int32], first: wp.array[wp.int32], above: wp.array[wp.int32], floor: float, before: wp.array[wp.int32], held: wp.array[wp.int32]):
    """Does something carry this cloth? The floor or a nearly level part of the body (a lap, the back of someone kneeling) right below it, or below the cloth between it and the place where it is fixed."""
    i = wp.tid()
    if hangs[i] == 0: held[i] = 0; return
    h = wp.where(q[i][2] < floor + 0.03, 1, 0)
    for k in range(first[i], first[i + 1]): h = wp.max(h, before[above[k]])
    if h == 0:
        a = wp.mesh_query_point_no_sign(mesh, q[i], 0.03)
        if a.result and wp.mesh_eval_face_normal(mesh, a.face)[2] > 0.7: h = 1
    held[i] = h


@wp.kernel
def mark_floating(q: wp.array[wp.vec3], qd: wp.array[wp.vec3], frame_v: wp.vec3, ids: wp.array[wp.int32], ghost: int, target: wp.array[wp.vec3], hangs: wp.array[wp.int32], held: wp.array[wp.int32], length: wp.array[float], undo: wp.array[float], on: wp.array[wp.int32]):
    """Hanging cloth that rests in the air although nothing carries it and its own place is clearly lower: a coarse sheet that is twisted or curved stands up by itself, real cloth would fall."""
    k = wp.tid(); i = ids[k]
    if hangs[i] == 0 or held[i] == 1: return
    led = undo[i] > 0.0
    if q[i][2] - target[ghost + k][2] > wp.where(led, 0.08, FLOAT) * length[i] and (led or wp.length(qd[i] + frame_v) < 0.25): on[i] = 1


@wp.kernel
def knots(on: wp.array[wp.int32], hangs: wp.array[wp.int32], bad: wp.array[wp.int32], dt: float, first: float, tie: wp.array[float], wait: wp.array[float], undo: wp.array[float], lost: wp.array[wp.int32]):
    """tie: for how long a point of hanging cloth has been part of a knot (it goes through cloth or is folded back). A knot that has not opened after a while never does; its points are then led back to their place through everything
    (undo: since when, a second at most) until it is open. Only where that place is free (bad = 0). A point that gets into a knot again and again has to wait four times as long every time, or cloth at rest would twitch."""
    i = wp.tid()
    if hangs[i] == 0: return
    t = wp.where(on[i] == 1, tie[i] + dt, wp.max(0.0, tie[i] - 4.0 * dt))
    if on[i] == 0: wait[i] = wp.max(first, wait[i] - 0.5 * dt)
    if undo[i] > 0.0:
        undo[i] += dt; lost[i] = 1; t = wp.min(t, 0.1)
        if t <= 0.0 or bad[i] == 1 or undo[i] > 1.0: undo[i] = 0.0; lost[i] = 2; t = 0.0
    elif t > wait[i] and bad[i] == 0: undo[i] = dt; lost[i] = 1; t = 0.1; wait[i] = wp.min(4.0 * wait[i], 8.0)
    tie[i] = t


@wp.kernel
def lead_back(q: wp.array[wp.vec3], ids: wp.array[wp.int32], ghost: int, undo: wp.array[float], step: float, target: wp.array[wp.vec3], ke: wp.array[float]):
    k = wp.tid(); i = ids[k]
    if undo[i] > 0.0: d = target[ghost + k] - q[i]; target[ghost + k] = q[i] + d * wp.min(1.0, step / wp.max(wp.length(d), 1.0e-6)); ke[k] = LEASH_KE


def curve(p, i, t):
    n = len(p) - 1; a, b, c, d = (p[np.clip(i + k, 0, n)] for k in (-1, 0, 1, 2)); return 0.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t ** 3)


class Cloth:
    """What does not depend on the action: which points move, the sheet, the part of the body that can be touched."""

    def __init__(s, job, body_tri):
        from vcb_io import to_sim
        o, g = job.set, job.garment; s.tri = g.tri; rest = to_sim(g.p); s.free = job.free; s.areas = A = Regions(job); thr = np.maximum(.01, A.points("fixed_below", o["fixed_below"])); s.thr = thr; pc = pieces(rest, g.tri); use = np.zeros(len(rest), bool); s.pieces = []
        root = A.root; r0, r1 = A.bones("float_root", o.get("float_root", .4)), A.bones("float_next", o.get("float_next", .85))
        s.pc, s.floating = pc, np.zeros(len(rest), bool); by = np.where(job.depth < 0, 0., np.where(job.chain[root] < 3, 0., np.where(job.depth == 0, r0, np.where(job.depth == 1, r1, 1.))))
        for k in range(pc.max() + 1):
            m = pc == k
            if o.get("floating", True) and (s.free[m] >= thr[m]).all():
                f = g.W[m] @ by
                if f.min() < .9 and (f >= thr[m]).any(): s.free[m] = f; s.floating |= m; use |= m; s.pieces.append({"points": int(m.sum()), "free": int((f >= thr[m]).sum()), "simulated": True, "floating": True}); continue
            fixed = int((s.free[m] < thr[m]).sum()); loose = int(m.sum()) - fixed
            if loose == 0: continue
            if fixed: use |= m
            s.pieces.append({"points": int(m.sum()), "free": loose, "simulated": bool(fixed)})
        if not use.any(): raise BakeError("衣服上没有可以模拟的部分：能自由运动的布片都没有固定点。可以在“强制跟随身体的骨骼”里填一根把它固定住的骨骼。")
        s.use = use; s.node, s.nt, s.info = weld(rest, g.tri, use, group=np.where(s.floating, pc, -1)); s.V = np.where(s.node >= 0)[0]; s.n = int(s.node.max()) + 1; s.count = np.bincount(s.node[s.V], minlength=s.n)[:, None].astype(float)
        s.fn = s.mean(s.free[:, None])[:, 0]; s.dyn = s.fn >= (s.mean(thr[:, None])[:, 0] if np.ptp(thr) > 0 else thr[0]); s.share = s.mean(A.share) if A.list else np.zeros((s.n, 0)); s.owned = s.mean(A.owned[:, None].astype(float))[:, 0] > .5
        s.rest_nodes = s.mean(rest); loose = s.mean(s.floating[:, None].astype(float))[:, 0] > 0; s.dist, s.end = s.strands(); f = np.where(loose, s.fn, s.end); own = np.zeros(s.n, bool)
        if A.list: own = s.share[:, [("hold" in r["set"]) or ("slack" in r["set"]) for r in A.list]].sum(1) >= .5; f[own] = s.fn[own]     # an area with its own numbers uses them point by point
        s.hold = np.where(s.dyn, s.at("hold", o["hold"]) * (1 - f), 0); slack = s.at("slack", float(o.get("slack", 0))) / 100
        s.reach = np.where(s.dyn & (f < .999) & (slack > 0), slack * f / np.maximum(1 - f, 1e-3), 1e3)                                # metres; 1e3 = no leash
        swing = s.at("swing", float(o.get("swing", SWING))); rope = np.minimum(2 * np.sin(np.radians(np.clip(swing, 1, 180)) / 2) * s.dist, s.dist ** 2 / (2 * s.at("curl", float(o.get("curl", CURL))) / 100)); q = s.dyn & ~loose
        s.reach[q] = np.minimum(s.reach[q], rope[q]); s.free_hanging = q & (s.reach >= rope); s.hangs = s.to_the_end(s.free_hanging); s.hung = int(s.free_hanging.sum()); s.stay = ~q | (own & ~s.free_hanging)                                                 # stay: only the bones count (ribbons, areas with their own numbers)
        s.limb, s.body_limb = s.worn_on(job, loose); s.piece = np.zeros(s.n, int); s.piece[s.node[s.V]] = pc[s.V]; s.upper, s.body_upper = s.from_outside(job); s.stuffing = s.stuff() if s.info["bag_points"] else np.zeros((0, 2), int); s.bag = np.isin(np.arange(s.n), s.stuffing); s.bag[np.unique(s.nt[s.bag[s.nt].any(1)])] |= len(s.stuffing) > 0
        if not s.dyn.any(): raise BakeError("在“固定程度” %.0f%% 下没有任何布料点能动，请调低它。" % (100 * thr.min()))
        s.moving = np.zeros(len(rest), bool); s.moving[s.V[s.dyn[s.node[s.V]]]] = True                  # garment points the simulation decides
        from vcb_io import to_sim as ts
        b = ts(job.body.p); top = rest[s.moving][:, 2].max() + .10; keep = b[:, 2] < top; s.bt_all = body_tri; bt = body_tri[keep[body_tri].all(1)]
        if len(bt) < 4: raise BakeError("衣服附近没有找到角色身体的面，请检查角色网格体。")
        s.bsel = np.unique(bt); mp = -np.ones(len(b), int); mp[s.bsel] = np.arange(len(s.bsel)); s.bt = mp[bt]; mv = rest[s.moving]
        s.near = np.concatenate([np.linalg.norm(q[:, None] - mv[None], axis=2).min(1) for q in np.array_split(b[s.bsel], max(1, len(s.bsel) // 400))]) < .10

    def strands(s):
        """What the shape of the cloth says about every moving node: its distance from the fixed cloth, measured along the cloth, and how free the cloth is at the far end of the strand it lies on.
        Both change evenly from node to node. The weights themselves do not: next to the waist they jump, and leashes of very different length side by side tie a knot."""
        E, _ = edge_counts(s.nt); L = np.linalg.norm(s.rest_nodes[E[:, 0]] - s.rest_nodes[E[:, 1]], axis=1); s.beside = nb = [[] for _ in range(s.n)]; d = np.where(s.dyn, np.inf, 0.); todo = [(0., int(i)) for i in np.where(~s.dyn)[0]]; end = s.fn.copy()
        for (a, b), l in zip(E.tolist(), L.tolist()): nb[a].append((b, l)); nb[b].append((a, l))
        while todo:
            v, i = heapq.heappop(todo)
            if v > d[i]: continue
            for j, l in nb[i]:
                if v + l < d[j]: d[j] = v + l; heapq.heappush(todo, (d[j], j))
        for i in np.argsort(-d):                                             # from the ends towards the fixed cloth
            out = [end[j] for j, _ in nb[i] if d[j] > d[i]]
            if s.dyn[i] and out: end[i] = np.mean(out)
        return d, end

    def to_the_end(s, m):
        """Of the nodes m only those whose cloth is like that right down to its end. A sleeve that is loose at the elbow and held at the wrist does not hang."""
        low = m.astype(float)
        for i in np.argsort(-s.dist):
            out = [low[j] for j, _ in s.beside[i] if s.dist[j] > s.dist[i]]
            if m[i] and out: low[i] = np.mean(out)
        return m & (low > .5)

    def worn_on(s, job, floating):
        """Sleeves and trouser legs: the limb a piece of cloth is worn on, for the nodes of the cloth and the points of the body (-1 = none). A limb is a branch of the skeleton with less than a quarter of the body on it, taken as high up as possible.
        Cloth that hangs right down to its end or is a piece of its own is not worn on a limb. No bone names."""
        b, g = job.body, job.garment; top = b.W.argmax(1); size = np.bincount(top, minlength=len(b.bones)).astype(float); up = np.asarray(b.parent)
        for i in range(len(up) - 1, -1, -1):
            if up[i] >= 0: size[up[i]] += size[i]
        limb = np.full(len(up), -1)
        for i, p in enumerate(up):
            if size[i] < .25 * len(top): limb[i] = limb[p] if p >= 0 and limb[p] >= 0 else i
        on = np.full(len(g.bones), -1)                                       # garment bone -> limb of the character bone it hangs on
        for i, p in enumerate(g.parent): on[i] = limb[s_link] if (s_link := job.link[i]) >= 0 else (on[p] if p >= 0 else -1)
        ids = np.unique(on[on >= 0]); out = np.full(s.n, -1)
        s.on_limb = np.full(s.n, -1)                                         # the same for all nodes, fixed ones too
        if len(ids): w = s.mean(np.stack([g.W[:, on == k].sum(1) for k in ids], 1)); k = w.argmax(1); q = (w.max(1) > .5) & ~s.hangs & ~floating; out[q] = ids[k[q]]; q = w.max(1) > .5; s.on_limb[q] = ids[k[q]]
        return out, limb[top]

    def from_outside(s, job):
        """Arms and the cloth that hangs from the waist. -> for the nodes and for the points of the body: 1 = belongs to such an arm, 2 = cloth that hangs from further down, 0 = anything else.
        A limb that starts below the place cloth hangs from lies under it and carries it: legs under a skirt, arms under a cape. One that starts clearly above it (ABOVE) and is long enough to get there comes from outside and goes wherever the animation wants.
        Only limbs that wear cloth of which nothing is simulated: a simulated sleeve gives way by itself, and a bare arm pushes the cloth aside as before. No bone names."""
        from vcb_io import to_sim
        z = s.rest_nodes[:, 2]; far = np.where(np.isfinite(s.dist), s.dist, np.inf); at = np.arange(s.n); alone = s.dyn & ~np.isfinite(s.dist)
        for i in np.argsort(far):                                            # the fixed node every moving node hangs from
            up = [(s.dist[j] + l, j) for j, l in s.beside[i] if s.dist[j] < s.dist[i]] if s.dyn[i] and not alone[i] else []
            if up: at[i] = at[min(up)[1]]
        for k in np.unique(s.piece[alone]): m = np.where(alone & (s.piece == k))[0]; at[m] = m[z[m].argmax()]           # a piece of its own: its highest node
        body = to_sim(job.body.p); low, up, h = z[at[s.dyn]].min(), [], np.inf
        for l in np.unique(s.body_limb[s.body_limb >= 0]):
            p = body[s.body_limb == l]; top = np.percentile(p[:, 2], 95); long = np.linalg.norm(p - p[p[:, 2] >= top].mean(0), axis=1).max()                             # where it starts, how far it reaches (an ear never gets to a skirt)
            if (s.on_limb == l).any() and not s.dyn[s.on_limb == l].any() and low + ABOVE < top < low + long: up.append(l); h = min(h, top)
        if not up: return np.zeros(s.n, int), np.zeros(len(body), int)
        mine = np.isin(s.on_limb, up); hang = s.dyn & (z[at] < h - ABOVE) & ~mine[at] & ~mine
        return np.where(mine, 1, np.where(hang, 2, 0)), np.isin(s.body_limb, up).astype(int)

    def stuff(s):
        """Pairs of nodes on the two faces of a thin bag that hold each other at a distance."""
        N, E = vnormals(s.rest_nodes, s.nt), edge_counts(s.nt)[0]; I, J, D = close_pairs(s.rest_nodes, BAG); d = s.rest_nodes[J] - s.rest_nodes[I]; dot = lambda a, b: np.einsum("ij,ij->i", a, b); at_all = np.unique(s.nt)
        k = (s.piece[I] == s.piece[J]) & (s.dyn[I] | s.dyn[J]) & (dot(N[I], N[J]) < -.2) & (dot(d, N[I]) < 0) & (dot(d, N[J]) > 0) & np.isin(I, at_all) & np.isin(J, at_all) & ~np.isin(I * s.n + J, E[:, 0] * s.n + E[:, 1]); I, J, D = I[k], J[k], D[k]; got, out = np.zeros(s.n, int), []
        for x in np.argsort(D, kind="stable"):                               # the nearest ones first, three for every node
            if min(got[I[x]], got[J[x]]) < 3: out.append((I[x], J[x])); got[I[x]] += 1; got[J[x]] += 1
        return np.array(out, int).reshape(-1, 2)

    def at(s, key, base):
        """A setting at every node, with what the areas change."""
        return s.areas.mix(key, base, s.share)

    def mean(s, x): return np.stack([np.bincount(s.node[s.V], x[s.V][:, k], s.n) for k in range(x.shape[1])], 1) / s.count


def areas(model, c, o, x):
    """Weight and stiffness where an area has its own. The cloth triangles come first in the model, in the order of c.nt."""
    A, nf, damp = c.areas, len(c.nt), float(o.get("damping", 1)); face = lambda key, base: across(c.at(key, base), base, c.owned, c.nt)
    if A.has("density"):
        rho = face("density", o["density"]); w = np.linalg.norm(np.cross(x[c.nt[:, 1]] - x[c.nt[:, 0]], x[c.nt[:, 2]] - x[c.nt[:, 0]]), axis=1) / 6; add = np.zeros(c.n)
        for k in range(3): np.add.at(add, c.nt[:, k], w * (rho - o["density"]))
        m = model.particle_mass.numpy(); m[:c.n] += add; assert m[:c.n].min() >= 0; model.particle_mass.assign(m); model.particle_inv_mass.assign(np.where(m > 0, 1 / np.maximum(m, 1e-20), 0))
    if A.has("stretch") or A.has("damping"):
        t = model.tri_materials.numpy(); k = face("stretch", o["stretch"]); t[:nf, 0] = k; t[:nf, 1] = k; t[:nf, 2] = TRI_KD * face("damping", damp); model.tri_materials.assign(t)
    if A.has("bend") or A.has("damping"):
        e = model.edge_indices.numpy()[:, 2:4]; q = (e < c.n).all(1); t = model.edge_bending_properties.numpy(); side = lambda key, base: across(c.at(key, base), base, c.owned, e[q])
        t[q, 0] = side("bend", o["bend"]); t[q, 1] = EDGE_KD * side("damping", damp); model.edge_bending_properties.assign(t)


def firm_bags(model, c):
    """A thin closed bag of triangles is like a plastic bottle: pushed in, it has a second shape with every edge as long as before, and cloth is too weak against bending to pop back. What is stuffed keeps its shape better."""
    if not len(c.stuffing) or BAG_BEND == 1: return
    e = model.edge_indices.numpy(); q = ((e >= 0) & (e < c.n)).all(1); q[q] = c.bag[e[q]].all(1); t = model.edge_bending_properties.numpy(); t[q] *= BAG_BEND; model.edge_bending_properties.assign(t)


def colours(b, pairs):
    """Groups of points the solver may move at the same time: no two of a group share a triangle or a bit of stuffing."""
    from newton._src.sim.graph_coloring import ColoringAlgorithm, color_graph, construct_particle_graph
    m = np.array(b.tri_materials); g = construct_particle_graph(np.array(b.tri_indices, dtype=np.int32), (m[:, 0] != 0) | (m[:, 1] != 0), None, None, None, None); g = g.numpy() if hasattr(g, "numpy") else np.asarray(g)
    g = np.unique(np.sort(np.concatenate([g, pairs.astype(g.dtype)]), 1), axis=0); b.particle_color_groups = color_graph(b.particle_count, wp.array(g, dtype=int, device="cpu"), True, 1.1, ColoringAlgorithm.MCS)


def floor_height(body, dtf):
    """The floor for every frame (metres). It is the height 0 of the character; where the body itself goes below that (knees, a seat), as low as the body, so that cloth is never squeezed between the two."""
    low = np.minimum(0, body[:, :, 2].min(1)) - .01; n = max(1, int(round(.1 / dtf))); return np.array([low[max(0, f - n):f + n + 1].min() for f in range(len(low))])


def simulate(job, cloth, clip, tick, redo=None):
    """-> simulated garment points for every frame of the clip [F, V, 3], report. tick(fraction) raises when the user cancels.
    redo: (points of an earlier run, mask of the cloth nodes to simulate again, first frame, vcb_round.Guard). Everything else moves exactly as it did there."""
    o, c, q = job.set, cloth, QUALITY[job.set["quality"]]; F, dtf = len(clip.frames), clip.dt; margin = o["margin"] / 100; ng = c.n; dyn = c.dyn
    skin = np.stack([c.mean(clip.garm[f]) for f in range(F)]); fl = c.mean(c.floating[:, None].astype(float))[:, 0] > .5; org = skin[:, ~dyn & ~fl if (~dyn & ~fl).any() else ~dyn].mean(1); body = clip.body[:, c.bsel]; bl = body - org[:, None]; sl = skin - org[:, None]; nb = len(c.bsel); f0 = 0; first_skin = skin[0]
    if redo: done_, mask, f0, guard = redo; old = np.stack([c.mean(x) for x in done_]); dyn = dyn & mask; skin = np.where(dyn[None, :, None], skin, old); sl = skin - org[:, None]; guard.start(org, margin)
    way = np.linalg.norm(np.diff(bl, axis=0), axis=2) * 1000; st = lambda m: np.percentile(way[:, m], 99.5, axis=1) if m.any() else np.zeros(F - 1)
    nsub = np.clip(np.ceil(1.25 * np.maximum(st(c.near) / q["mm"], st(~c.near) / q["mm_far"])), *q["sub"]).astype(int); v_prev = (org[f0 + 1] - org[f0]) / dtf if not f0 else (org[f0] - org[f0 - 1]) / dtf
    w = o["air_flow"]; wind = wp.vec3(w[0] / 100, -w[1] / 100, w[2] / 100)
    bp = wp.array(bl[0], dtype=wp.vec3); bm = wp.Mesh(points=bp, indices=wp.array(c.bt.reshape(-1), dtype=wp.int32)); ids = wp.array(np.where(dyn)[0], dtype=wp.int32); p = wp.array(sl[0], dtype=wp.vec3)
    free_arms = bool(o.get("aside", True)); through = (c.upper == 2) & free_arms; rest_of = c.bt[(c.body_upper[c.bsel][c.bt] == 0).any(1)] if through.any() else c.bt                     # what the arms go through touches the body without its arms
    bm2 = wp.Mesh(points=bp, indices=wp.array(rest_of.reshape(-1), dtype=wp.int32)) if through.any() else bm; skin2 = wp.array(rest_of.astype(np.int32), dtype=wp.int32)

    def split(numbers, nodes):
        """Points by the body they touch -> [(mesh, its faces, numbers of the points)]. numbers: where the points are stored, nodes: which cloth nodes they are."""
        numbers, k = np.asarray(numbers, int), through[np.asarray(nodes, int)]; return [(m, f, wp.array(numbers[q], dtype=wp.int32)) for m, f, q in ((bm, 0, ~k), (bm2, 1, k)) if q.any()]
    mine = split(np.where(dyn)[0], np.where(dyn)[0])
    for _ in range(4):
        for m, _f, i in mine: wp.launch(push_out, dim=len(i), inputs=[m.id, p, i, margin])
    start = p.numpy(); b = newton.ModelBuilder(up_axis=newton.Axis.Z, gravity=(0., 0., -9.81))

    def add(x, t, rho, a, kd, ek, ed): b.add_cloth_mesh(pos=wp.vec3(0., 0., 0.), rot=wp.quat_identity(), scale=1., vel=wp.vec3(0., 0., 0.), vertices=[wp.vec3(*y) for y in x], indices=t.reshape(-1).tolist(), density=rho, tri_ke=a, tri_ka=a, tri_kd=kd, edge_ke=ek, edge_kd=ed, particle_radius=margin)
    add(sl[0], c.nt, o["density"], o["stretch"], TRI_KD * float(o.get("damping", 1)), o["bend"], EDGE_KD * float(o.get("damping", 1))); add(bl[0], c.bt, 1., 1e3, 0., 0., 0.); g0 = b.particle_count; gh = np.where((c.hold > 1e-3) | (c.reach < 100))[0]
    for k, n in enumerate(gh): b.add_particle(wp.vec3(*sl[0][n]), wp.vec3(0., 0., 0.), 1e-3, radius=0.); b.add_spring(int(n), g0 + k, max(float(c.hold[n]), 1e-6), 0., 0.)
    for i, j in c.stuffing.tolist(): b.add_spring(i, j, STUFF_KE, STUFF_KD, 0.)
    if len(c.stuffing): colours(b, c.stuffing)
    else: b.color()
    model = b.finalize(); areas(model, c, o, sl[0]); firm_bags(model, c); model.soft_contact_ke, model.soft_contact_kd, model.soft_contact_mu = CONTACT_KE, CONTACT_KD, o["friction"]; N = model.particle_count
    kin = np.ones(N, bool); kin[:ng] = ~dyn; flag = model.particle_flags.numpy(); flag[kin] |= int(newton.ParticleFlags.KINEMATIC); model.particle_flags.assign(flag)
    vm = {g0 + k: list(range(model.tri_count)) for k in range(len(gh))}
    # Neighbouring faces do check each other, so a fold cannot go through itself. What is closer than 1.5 x margin in the rest shape never touches: neighbours, panels that lie on each other, cloth that lies on the skin,
    # and the body with itself (which would cost two thirds of the time).
    room, most = 256 if through.any() or len(c.stuffing) else 512, 0         # places for contacts of one edge; most of the time goes into looking through empty ones. The busiest edge of moving cloth is written into the report
    sol = newton.solvers.SolverVBD(model, iterations=q["iterations"], particle_enable_self_contact=True, particle_self_contact_margin=margin, particle_self_contact_gap=margin / 2, particle_topological_contact_filter_threshold=1, particle_rest_shape_contact_exclusion_radius=margin * REST_NEAR, particle_vertex_contact_buffer_size=128, particle_edge_contact_buffer_size=room,
                                   particle_external_vertex_contact_filtering_map=vm or None)
    lost, far = wp.zeros(ng, dtype=wp.int32), wp.array(np.where(c.reach < 100, c.reach + LOST, 1e3)[gh], dtype=float); detect, near = sol._collision_detection_penetration_free, sol.trimesh_collision_info
    pull, cross, nx, sides = float(o.get("untangle", PULL)), wp.zeros(4096, dtype=wp.vec2i), wp.zeros(1, dtype=int), int((model.edge_indices.numpy()[:, 2:4] < ng).all(1).sum()); sheet = wp.Mesh(points=wp.array(sl[0], dtype=wp.vec3), indices=wp.array(c.nt.reshape(-1), dtype=wp.int32)); mov, shape = wp.array(dyn.astype(np.int32), dtype=wp.int32), wp.array(c.rest_nodes, dtype=wp.vec3)
    heal, hangs, on, bad, tie, undo = float(o.get("heal", HEAL)) * bool(pull > 0 and c.hangs.any()), wp.array(c.hangs.astype(np.int32), dtype=wp.int32), wp.zeros(ng, dtype=wp.int32), wp.zeros(ng, dtype=wp.int32), wp.zeros(ng, dtype=float), wp.zeros(ng, dtype=float); wait, off = wp.full(ng, heal, dtype=float), wp.zeros(ng, dtype=float)

    far_from = np.where(np.isfinite(c.dist), c.dist, 0)                      # a bag is as stiff as its thickness: it stands off its place by some centimetres right where it begins, and that is no knot
    up = [[j for j, _ in c.beside[i] if c.dist[j] < c.dist[i]] for i in range(ng)]; first, above = wp.array(np.cumsum([0] + [len(x) for x in up]), dtype=wp.int32), wp.array(np.array([j for x in up for j in x] or [0]), dtype=wp.int32); held, held0, length = wp.zeros(ng, dtype=wp.int32), wp.zeros(ng, dtype=wp.int32), wp.array(np.where(c.bag, np.maximum(BAG_STANDS, far_from), far_from), dtype=float)
    late = wp.zeros(max(1, len(gh)), dtype=float); loose = wp.array(c.free_hanging.astype(np.int32), dtype=wp.int32); skin_tri, skin_speed, moved = wp.array(c.bt.astype(np.int32), dtype=wp.int32), wp.zeros(nb, dtype=float), np.linalg.norm(np.diff(bl, axis=0), axis=2) / dtf; speed, was = wp.zeros(ng, dtype=float), wp.array(sl[0], dtype=wp.vec3); floor = floor_height(clip.body, dtf) if o.get("ground", True) else None
    tired, before = wp.zeros(ng, dtype=float), wp.array(sl[0], dtype=wp.vec3); cover, move, hit = float(o.get("cover", .2)) / 100, wp.zeros(ng, dtype=wp.vec3), wp.zeros(ng, dtype=float)

    limb = np.full(N, -1); limb[:ng] = c.limb; limb[ng:ng + nb] = c.body_limb[c.bsel]; ei = model.edge_indices.numpy()[:, 2:4]; worn = bool(o.get("sleeves", True)) and pull > 0 and ((c.limb >= 0) & dyn).any(); limb = wp.array(limb if o.get("own", worn) else np.full(N, -1), dtype=wp.int32)
    which = wp.array(np.where(((ei >= ng) & (ei < ng + nb)).all(1) & np.isin(c.body_limb[c.bsel][np.clip(ei - ng, 0, nb - 1)], np.unique(c.limb[c.limb >= 0])).all(1))[0], dtype=wp.int32); worn = worn and len(which) > 0 and bool(o.get("through", True)); poke, npoke = wp.zeros(4096, dtype=wp.vec2i), wp.zeros(1, dtype=int)
    onp, tiredp, beforep, movn, faces = wp.zeros(N, dtype=wp.int32), wp.zeros(N, dtype=float), wp.array(np.concatenate([sl[0], bl[0], sl[0][gh]]), dtype=wp.vec3), wp.array(np.concatenate([dyn, np.zeros(N - ng, bool)]).astype(np.int32), dtype=wp.int32), len(c.nt)

    loose_edges = (np.r_[dyn, np.zeros(N - ng, bool)][model.edge_indices.numpy()[:, 2:4]]).any(1)
    aside, thick = bool(through.any() or len(c.stuffing)), BAG if len(c.stuffing) else 0.; upper = np.zeros(N, np.int32); upper[:ng] = c.upper * free_arms; upper[ng:ng + nb] = c.body_upper[c.bsel] * free_arms; both = [wp.array(upper, dtype=wp.int32), shape, wp.array(vnormals(c.rest_nodes, c.nt), dtype=wp.vec3), wp.array(c.piece, dtype=wp.int32), thick]; cross0 = wp.zeros_like(cross); n0 = wp.zeros(1, dtype=int)

    def crossed(points, flag=None):
        """Crossings of the sheet with these points -> cross, nx; the points concerned are marked in flag."""
        wp.copy(sheet.points, points, 0, 0, ng); sheet.refit(); nx.zero_(); wp.launch(find_crossings, dim=sides, inputs=[sheet.id, sheet.points, model.edge_indices, model.tri_indices, mov, shape, margin * REST_NEAR], outputs=[cross, nx])
        if aside: wp.copy(cross0, cross); wp.copy(n0, nx); nx.zero_(); wp.launch(real_crossings, dim=len(cross), inputs=[cross0, n0, model.edge_indices, model.tri_indices, *both], outputs=[cross, nx])
        if flag is not None: flag.zero_(); wp.launch(mark, dim=len(cross), inputs=[model.edge_indices, model.tri_indices, cross, nx], outputs=[flag])

    def detect_and_let_go(*a, **k):
        detect(*a, **k); points, edges = near.vertex_colliding_triangles, near.edge_colliding_edges
        if len(gh): wp.launch(let_go_points, dim=len(points) // 2, inputs=[points, model.tri_indices, lost, limb]); wp.launch(let_go_edges, dim=len(edges) // 2, inputs=[edges, model.edge_indices, lost, limb])
        if aside: wp.launch(pass_points, dim=len(points) // 2, inputs=[points, model.tri_indices, *both]); wp.launch(pass_edges, dim=len(edges) // 2, inputs=[edges, model.edge_indices, *both])
        if pull > 0: wp.launch(free_points, dim=len(points) // 2, inputs=[points, model.edge_indices, cross, nx]); wp.launch(free_edges, dim=len(edges) // 2, inputs=[edges, model.edge_indices, model.tri_indices, cross, nx])
        if worn: wp.launch(free_points, dim=len(points) // 2, inputs=[points, model.edge_indices, poke, npoke]); wp.launch(free_edges, dim=len(edges) // 2, inputs=[edges, model.edge_indices, model.tri_indices, poke, npoke])
    sol._collision_detection_penetration_free = detect_and_let_go
    drag = wp.array(c.at("drag", o["drag"] * np.where(fl > .5, o.get("float_drag", 3.), 1.)), dtype=float); s0, s1, ctl = model.state(), model.state(), model.control(); q0 = s0.particle_q.numpy(); q0[:ng][dyn] = start[dyn]
    if redo:
        ol = old - org[:, None]; q0[:ng] = ol[f0]; q0[ng:ng + nb] = bl[f0]; q0[g0:] = sl[f0][gh]; bp.assign(bl[f0].astype(np.float32)); was.assign(sl[f0].astype(np.float32)); before.assign(sl[f0].astype(np.float32)); beforep.assign(np.concatenate([sl[f0], bl[f0], sl[f0][gh]]).astype(np.float32))
        if f0: v = s0.particle_qd.numpy(); v[:ng] = (ol[f0] - ol[f0 - 1]) / dtf; s0.particle_qd.assign(v)
    s0.particle_q.assign(q0); ctl.particle_target_q = wp.zeros(N, dtype=wp.vec3)
    tg = np.concatenate([sl, bl, sl[:, gh]], 1).astype(np.float32); pid = split(np.concatenate([np.where(~dyn)[0], g0 + np.arange(len(gh))]), np.concatenate([np.where(~dyn)[0], gh])); wt = [wp.array(tg[0], dtype=wp.vec3) for _ in range(4)]; grav = model.gravity.numpy()
    cl = np.stack([c.mean(x) for x in clip.carry])[:, gh] - org[:, None]; cl[:, c.stay[gh]] = sl[:, gh][:, c.stay[gh]]; sk, ct = wp.zeros(max(1, len(gh)), dtype=wp.vec3), [wp.zeros(max(1, len(gh)), dtype=wp.vec3) for _ in range(4)]; cid, gp = split(np.arange(len(gh)), gh), split(g0 + np.arange(len(gh)), gh); f2 = through[c.nt].any(1); cover_faces = [(m, k, wp.array(c.nt[q].astype(np.int32), dtype=wp.int32)) for m, k, q in ((bm, 0, ~f2), (bm2, 1, f2)) if q.any()]
    flat, side, fold = wp.clone(model.edge_rest_angle), wp.zeros(model.edge_count, dtype=wp.int32), wp.zeros(model.edge_count, dtype=float)
    gid, hold, reach = wp.array(gh, dtype=wp.int32), wp.array(c.hold[gh], dtype=float), wp.array(c.reach[gh], dtype=float); assert model.spring_count == len(gh) + len(c.stuffing)
    out = np.zeros((F, ng, 3)) if not redo else old.copy(); out[f0] = start + org[0] if not redo else old[f0]; cn, cd = wp.zeros(1, dtype=int), wp.zeros(1, dtype=float); pushed, away, led = np.zeros(F), np.zeros(F), np.zeros(F); t0 = time.time(); done, total = 0, nsub[f0:].sum()
    for f in range(f0 + 1, F):
        ns = int(nsub[f - 1]); dt = dtf / ns; cn.zero_(); skin_speed.assign(moved[max(0, f - max(1, int(round(.5 / dtf)))):f].max(0).astype(np.float32))
        for k, a in enumerate(wt): a.assign(tg[np.clip(f - 2 + k, 0, F - 1)])
        if len(gh):
            for k, a in enumerate(ct): a.assign(cl[np.clip(f - 2 + k, 0, F - 1)].astype(np.float32))
        if redo: guard.frame(f)
        for i in range(ns):
            fv = (curve(org, f - 1, (i + 1) / ns) - curve(org, f - 1, i / ns)) / dt; grav[:] = np.array([0, 0, -9.81]) - (fv - v_prev) / dt; model.gravity.assign(grav); v_prev = fv
            wp.launch(catmull, dim=N, inputs=[*wt, (i + 1) / ns], outputs=[ctl.particle_target_q]); wp.copy(bp, ctl.particle_target_q, 0, ng, nb); bm.refit()
            if bm2 is not bm: bm2.refit()
            for m, _f, k in pid: wp.launch(push_out, dim=len(k), inputs=[m.id, ctl.particle_target_q, k, margin])
            if len(gh):
                wp.launch(catmull, dim=len(gh), inputs=[*ct, (i + 1) / ns], outputs=[sk])
                for m, _f, k in cid: wp.launch(push_out, dim=len(k), inputs=[m.id, sk, k, margin])
                wp.launch(between, dim=len(gh), inputs=[s0.particle_q, ctl.particle_target_q, sk, gid, g0], outputs=[ctl.particle_target_q])
                for m, _f, k in gp: wp.launch(push_out, dim=len(k), inputs=[m.id, ctl.particle_target_q, k, margin])
            if len(gh): wp.launch(leash, dim=len(gh), inputs=[s0.particle_q, ctl.particle_target_q, gid, g0, hold, reach], outputs=[model.spring_stiffness, lost, off, far, loose, dt, late])
            s0.clear_forces(); wp.launch(air_drag, dim=ng, inputs=[s0.particle_qd, model.particle_mass, wp.vec3(*fv), drag, wind], outputs=[s0.particle_f])
            wp.launch(keep_side, dim=model.edge_count, inputs=[s0.particle_q, model.edge_indices, flat, side], outputs=[fold, model.edge_rest_angle])
            if pull > 0:
                if heal and i == 0: ideal = wp.clone(s0.particle_q); wp.launch(in_place, dim=len(gh), inputs=[gid, hangs, ctl.particle_target_q, g0], outputs=[ideal]); crossed(ideal, bad)
                crossed(s0.particle_q, on)
                if heal and aside and MOVED > 0: wp.launch(new_chance, dim=ng, inputs=[ctl.particle_target_q, before, wp.vec3(*(fv * dt)), MOVED, heal], outputs=[wait])
                wp.launch(patience, dim=ng, inputs=[on, ctl.particle_target_q, before, dt], outputs=[tired])
                if heal: wp.launch(mark_folds, dim=sides, inputs=[model.edge_indices, fold, hangs, undo, off], outputs=[on]); wp.copy(held0, held); wp.launch(prop, dim=ng, inputs=[bm2.id, s0.particle_q, hangs, first, above, float(floor[f] - org[f][2]) if floor is not None else -1e3, held0], outputs=[held]); wp.launch(mark_floating, dim=len(gh), inputs=[s0.particle_q, s0.particle_qd, wp.vec3(*fv), gid, g0, ctl.particle_target_q, hangs, held, length, undo], outputs=[on]); wp.launch(knots, dim=ng, inputs=[on, hangs, bad, dt, heal], outputs=[tie, wait, undo, lost]); wp.launch(lead_back, dim=len(gh), inputs=[s0.particle_q, gid, g0, undo, 1.5 * dt], outputs=[ctl.particle_target_q, model.spring_stiffness])
                wp.launch(pull_apart, dim=len(cross), inputs=[s0.particle_q, model.edge_indices, model.tri_indices, cross, nx, model.particle_mass, pull, tired], outputs=[s0.particle_f, ng])
                if worn:
                    npoke.zero_(); wp.launch(sleeve_through_skin, dim=sides, inputs=[bm.id, s0.particle_q, model.edge_indices, model.tri_indices, faces, limb, movn], outputs=[poke, npoke]); wp.launch(skin_through_sleeve, dim=len(which), inputs=[sheet.id, s0.particle_q, model.edge_indices, which, model.tri_indices, limb, movn], outputs=[poke, npoke])
                    onp.zero_(); wp.launch(mark, dim=len(poke), inputs=[model.edge_indices, model.tri_indices, poke, npoke], outputs=[onp]); wp.launch(patience, dim=N, inputs=[onp, ctl.particle_target_q, beforep, dt], outputs=[tiredp]); wp.launch(pull_apart, dim=len(poke), inputs=[s0.particle_q, model.edge_indices, model.tri_indices, poke, npoke, model.particle_mass, float(o.get("limb_pull", pull)), tiredp], outputs=[s0.particle_f, ng])
            wp.launch(pace, dim=ng, inputs=[ctl.particle_target_q, was, dt], outputs=[speed]); wp.copy(was, ctl.particle_target_q, 0, 0, ng)
            sol.step(s0, s1, ctl, None, dt); s0, s1 = s1, s0
            if redo: guard.step(s0.particle_q, s0.particle_qd, (i + 1) / ns, dt)
            if floor is not None: u = (i + 1) / ns; o0, o1 = curve(org, f - 1, i / ns), curve(org, f - 1, u); wp.launch(ground, dim=len(ids), inputs=[s0.particle_q, s1.particle_q, s0.particle_qd, ids, float(floor[f - 1] * (1 - u) + floor[f] * u - o1[2]), wp.vec3(*(o1 - o0)), wp.vec3(*fv), o["friction"]])
            for m, k, j in mine: wp.launch(push_count, dim=len(j), inputs=[m.id, s0.particle_q, j, PUSH, margin * .6, lost, cn, cd, limb, skin2 if k else skin_tri])
            if cover:
                move.zero_(); hit.zero_()
                for m, k, j in cover_faces: wp.launch(skin_in_front, dim=len(j), inputs=[m.id, s0.particle_q, j, hangs, lost, PUSH, cover, skin2 if k else skin_tri, skin_speed, speed, dt, move, hit])
                wp.launch(lift, dim=ng, inputs=[move, hit, s0.particle_q])
        if aside and f % 4 == 0: most = max(most, int(near.edge_colliding_edges_count.numpy()[loose_edges].max()))
        x = s0.particle_q.numpy()[:ng]; pushed[f] = cn.numpy()[0] / ns / dyn.sum(); done += ns
        if not np.isfinite(x).all(): raise BakeError("动画 %s 的布料在第 %d 帧模拟发散了。请把质量档位调高，或把布料拉伸硬度调低后重试。" % (clip.name, clip.frames[f]))
        out[f] = x + org[f]; away[f] = (lost.numpy() > 0).sum(); led[f] = (undo.numpy() > 0).sum(); tick(done / total)
    sec = time.time() - t0; nbr = np.zeros(ng, int)
    for x, y in edge_counts(c.nt)[0]: nbr[x], nbr[y] = y, x

    def basis(x): n = vnormals(x, c.nt); t = x[nbr] - x; t -= (t * n).sum(1, keepdims=True) * n; t /= np.linalg.norm(t, axis=1, keepdims=True) + 1e-12; return np.stack([t, np.cross(n, t), n], 2)
    V = c.V; nv = c.node[V]; loc = np.einsum("vji,vj->vi", basis(first_skin)[nv], clip.garm[0][V] - first_skin[nv]); vd = dyn[nv]; g = (redo[0] if redo else clip.garm).copy()
    for f in range(f0 + 1 if redo else 0, F): g[f][V[vd]] = (out[f][nv] + np.einsum("vij,vj->vi", basis(out[f])[nv], loc))[vd]
    a = clip.pre
    return g, {"seconds": round(sec, 1), "frames": F, "substeps": [int(nsub.min()), int(nsub.max())], "pushed_worst_percent": round(float(pushed[a:].max() * 100), 2), "deepest_push_cm": round(float(cd.numpy()[0] * 100), 2), "lost_points_mean": round(float(away[a:].mean()), 1), "lost_points_max": int(away[a:].max()), "contacts_per_edge_max": most, "contacts_room": room, "led_back_mean": round(float(led[a:].mean()), 1)}
