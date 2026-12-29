"""Numbers for the report, measured the same way for the original skinning, the simulated cloth and the baked bones. Input in sim space (metres)."""
import numpy as np
import warp as wp
wp.config.quiet = True
from vcb_weld import edge_counts


@wp.kernel
def near(m: wp.uint64, p: wp.array[wp.vec3], d: wp.array[float], n: wp.array[wp.vec3]):
    """Signed distance (negative inside) and the direction that leads out."""
    i = wp.tid(); q = wp.mesh_query_point_sign_winding_number(m, p[i], 6.0); d[i] = 9.0; n[i] = wp.vec3(0.0, 0.0, 1.0)
    if q.result:
        v = p[i] - wp.mesh_eval_position(m, q.face, q.u, q.v); L = wp.length(v); d[i] = q.sign * L; n[i] = wp.mesh_eval_face_normal(m, q.face)
        if L > 1.0e-4: n[i] = v / L * q.sign


@wp.kernel
def beside(m: wp.uint64, p: wp.array[wp.vec3], face: wp.array[int], bary: wp.array[wp.vec3]):
    """Nearest place on the body."""
    i = wp.tid(); q = wp.mesh_query_point_no_sign(m, p[i], 100.0)
    if q.result: face[i] = q.face; bary[i] = wp.vec3(q.u, q.v, 1.0 - q.u - q.v)


@wp.kernel
def depth(m: wp.uint64, p: wp.array[wp.vec3], o: wp.array[float]):
    i = wp.tid(); q = wp.mesh_query_point_sign_winding_number(m, p[i], 0.12); o[i] = 1.0
    if q.result: o[i] = q.sign * wp.length(p[i] - wp.mesh_eval_position(m, q.face, q.u, q.v))


@wp.kernel
def cross(m: wp.uint64, a: wp.array[wp.vec3], b: wp.array[wp.vec3], ea: wp.array[int], eb: wp.array[int], tri: wp.array[int], own: int, h: wp.array[int]):
    i = wp.tid(); d = b[i] - a[i]; L = wp.length(d); h[i] = 0
    if L < 1.0e-6: return
    dr = d / L; t0 = float(0.0)
    for k in range(16):
        q = wp.mesh_query_ray(m, a[i] + dr * t0, dr, L - t0)
        if not q.result: return
        same = False
        if own == 1:
            for j in range(3):
                v = tri[3 * q.face + j]
                if v == ea[i] or v == eb[i]: same = True
        if not same: h[i] = 1; return
        t0 = t0 + q.t + 1.0e-5
        if t0 >= L: return


def hits(p, t, a, e, own):
    ti = wp.array(t.reshape(-1), dtype=wp.int32); m = wp.Mesh(points=wp.array(p, dtype=wp.vec3), indices=ti); h = wp.zeros(len(e), dtype=int)
    wp.launch(cross, dim=len(e), inputs=[m.id, wp.array(a[e[:, 0]], dtype=wp.vec3), wp.array(a[e[:, 1]], dtype=wp.vec3), wp.array(e[:, 0], dtype=wp.int32), wp.array(e[:, 1], dtype=wp.int32), ti, own, h]); return h.numpy()


def measure(g, body, bt, gt, moving, skinned, loop, rate):
    """g: garment points [K, V, 3] at the keys. inside: moving points more than 2 mm in the body. cloth: edges that go through other cloth. shake: point minus the mean of its two neighbours in time, relative to the skinning."""
    E, _ = edge_counts(gt[moving[gt].any(1)]); inside, deep, thru, cloth = [], [], [], []
    for f in range(len(g)):
        m = wp.Mesh(points=wp.array(body[f], dtype=wp.vec3), indices=wp.array(bt.reshape(-1), dtype=wp.int32), support_winding_number=True); o = wp.zeros(int(moving.sum()), dtype=float); wp.launch(depth, dim=len(o), inputs=[m.id, wp.array(g[f][moving], dtype=wp.vec3), o]); o = o.numpy()
        inside.append((o < -.002).sum()); deep.append(max(0., -o.min() * 100)); thru.append((hits(body[f], bt, g[f], E, 0) > 0).sum()); cloth.append((hits(g[f], gt, g[f], E, 1) > 0).sum())
    q = (g - skinned)[:, moving] * 100; q = np.concatenate([q[-2:-1], q]) if loop else q; j = np.linalg.norm(q[1:-1] - (q[2:] + q[:-2]) / 2, axis=-1) * (rate / 60.) ** 2 if len(q) > 2 else np.zeros((1, 1))
    return {"inside_mean": round(float(np.mean(inside)), 1), "inside_max": int(max(inside)), "inside_worst_key": int(np.argmax(inside)), "deepest_cm": round(float(max(deep)), 1), "body_edges_mean": round(float(np.mean(thru)), 1), "cloth_edges_mean": round(float(np.mean(cloth)), 1), "cloth_edges_max": int(max(cloth)),
            "shake_mean_cm": round(float(j.mean()), 3), "shake_p99_cm": round(float(np.percentile(j, 99)), 2)}


def rest_cloth_edges(rest, gt, moving): E, _ = edge_counts(gt[moving[gt].any(1)]); return int((hits(rest, gt, rest, E, 1) > 0).sum())
