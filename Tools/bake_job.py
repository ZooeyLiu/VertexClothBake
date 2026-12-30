"""Background job of the VertexClothBake plugin.   python bake_job.py --job <folder>

Reads   request.json, character.bin, garment.bin, clip_XX.bin
Writes  status.json (progress, polled by the editor), result_XX.bin (local transforms of every garment bone at every key), clip_XX.npz (points, for offline comparison), report.json, report.html
Stops   as soon as cancel.json appears."""
import argparse, json, os, sys, time, traceback
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)


class Cancelled(Exception): pass


class Status:
    def __init__(s, path): s.path = path; s.data = {"state": "running", "stage": "启动", "progress": 0.0, "pid": os.getpid(), "clips": [], "error": ""}; s.last = 0.0; s.span = (0.0, 0.0); s.write(True)

    def write(s, force=False):
        now = time.time()
        if not force and now - s.last < .5: return
        s.last = now; f = os.path.join(s.path, "status.json"); tmp = f + ".tmp"
        with open(tmp, "w", encoding="utf-8") as h: json.dump(s.data, h, ensure_ascii=False)
        for k in range(20):                                                  # the editor may be reading the file at this moment
            try: os.replace(tmp, f); return
            except PermissionError: time.sleep(.05)

    def stage(s, text, a, b): s.data["stage"] = text; s.span = (a, b); s.tick(0.0, True); print("STAGE", text, flush=True)

    def tick(s, t, force=False):
        if os.path.exists(os.path.join(s.path, "cancel.json")): raise Cancelled()
        s.data["progress"] = round(float(s.span[0] + (s.span[1] - s.span[0]) * min(1.0, t)), 4); s.write(force)


def verdict(r):
    """Plain-language remarks. They describe the result, they do not block it."""
    b, k, c = r["bones"], r["skinned"], r["cloth"]; o = []
    if b["inside_mean"] > max(3.0, .02 * r["moving_points"]): o.append("骨骼结果平均每帧有 %.0f 个点进到身体里（最深 %.1f cm），建议看第 %d 帧。" % (b["inside_mean"], b["deepest_cm"], b["inside_worst_key"]))
    if r["error_loose_cm"] > 2: o.append("骨骼没有完全跟上布料：自由部分平均差 %.1f cm。" % r["error_loose_cm"])
    if r["error_half_cm"] > 2: o.append("腰线、袖口这类半固定的地方平均差 %.1f cm：%s" % (r["error_half_cm"], "已经优化过权重，剩下的差距来自骨骼数量。" if r["optimised"] else "它们有一部分权重绑在身体上，骨骼带不动，可以勾选“优化权重”。"))
    if b["shake_p99_cm"] > 1.0 and b["shake_p99_cm"] > 1.3 * c["shake_p99_cm"]: o.append("骨骼结果有抖动，比布料本身更抖。")
    if c["cloth_edges_mean"] > 1.5 * r["rest_cloth_edges"] + 20: o.append("布料自己穿自己比较多，裙片或袖口可能有打结、起皱。")
    if r["loop"] and r["round_gap_cm"] > 8: o.append("循环两圈之间相差约 %.1f cm，已经把首尾融合；想更稳可以增加循环圈数。" % r["round_gap_cm"])
    if r["edge_ride_cm"] > 5: o.append("固定和自由交界处的布料平均移动最多到 %.1f cm，腰线可能被顶起来，可以把“腰线松动范围”调小。" % r["edge_ride_cm"])
    return o


def write_cloth(file, job, k, points, moving):
    """The simulated points for the comparison in the editor: every vertex of the garment at every key, seen from the root bone, so that it follows the character however the root is played.
    int32 magic, keys, vertices, 0 | float 1 = decided by the simulation, per vertex | float x y z, per key and vertex (centimetres)"""
    import numpy as np
    from vcb_io import inverse, matrix, to_ue
    m = inverse(matrix(job.body_keys(k)[:, 0])); p = np.einsum("kab,kvb->kva", m[:, :, :3], to_ue(np.asarray(points, float))) + m[:, None, :, 3]; raw = job.garment.raw
    with open(file, "wb") as h: np.array([0x31424356, len(p), len(raw), 0], "<i4").tofile(h); np.asarray(moving, "<f4")[raw].tofile(h); p[:, raw].astype("<f4").tofile(h)


def run(path, st):
    t0 = time.time(); st.stage("启动计算程序", 0, .01)
    import numpy as np
    import warp as wp
    wp.config.quiet = True; wp.init(); gpu = wp.is_cuda_available()
    if gpu: wp.set_device("cuda:0")
    import vcb_check, vcb_fit, vcb_round, vcb_sim
    from vcb_io import BakeError, Clip, Job, compose, matq, matrix, to_sim, to_ue, outward
    wp.load_module(vcb_check, device="cpu"); st.stage("读取网格体", .01, .02); job = Job(path); notes = list(job.notes)
    if not gpu: notes.append("没有找到 NVIDIA 显卡，用 CPU 计算，会慢很多。")
    tri = outward(to_sim(job.body.p), job.body.tri); cloth = vcb_sim.Cloth(job, tri); left = [p for p in cloth.pieces if not p["simulated"]]
    if left: notes.append("有 %d 块布片没有固定点，没有参与模拟，会直接跟着身体走（共 %d 个点）。" % (len(left), sum(p["points"] for p in left)))
    hung = [p for p in cloth.pieces if p.get("floating")]
    if hung: notes.append("有 %d 块独立布片（例如飘带，共 %d 个点）和衣服不相连：每条骨链的第一节固定在身体上，往下逐渐放松。" % (len(hung), sum(p["points"] for p in hung)))
    rest = to_sim(job.garment.p); rest_edges = vcb_check.rest_cloth_edges(rest, job.garment.tri, cloth.moving); n = len(job.req["clips"]); near_edge = cloth.moving & (job.free < np.minimum(.99, cloth.thr + .25)) & ~cloth.floating
    print("GARMENT", len(job.garment.p), "points (UE", job.garment.raw_vertices, ") moving", int(cloth.moving.sum()), json.dumps(cloth.info), "body", len(job.body.p), "touchable", len(cloth.bsel), "pieces", cloth.pieces, flush=True)
    def told(): st.data["clips"] = [{"name": c["name"], "error": c.get("error", ""), "result": c.get("result", ""), "remarks": c.get("remarks", []) + c.get("notes", [])} for c in clips if c]; st.write(True)

    def pose(d, R, rig):
        """Rotations of the solve -> local and world transforms of all garment bones at the keys (a loop gets its last key back)."""
        clip, world = d["clip"], d["clip"].garment_world_keys; local = job.garment_local(world); q = matq(R); q = np.concatenate([q, q[:1]]) if clip.loop else q; before = local.copy()
        for i in range(1, len(q)): s = (q[i] * q[i - 1]).sum(-1, keepdims=True) < 0; q[i] = np.where(s, -q[i], q[i])                     # same turning direction from key to key
        local[:, rig.active, :4] = q; assert np.abs(np.delete(local, rig.active, 1) - np.delete(before, rig.active, 1)).max() == 0 and np.abs(local[:, :, 4:] - before[:, :, 4:]).max() == 0
        w2 = np.empty_like(world)
        for i, p in enumerate(job.garment.parent): w2[:, i] = local[:, i] if p < 0 else compose(local[:, i], w2[:, p])
        return local, w2

    def solve(d, **kw):
        clip, m = d["clip"], d["m"]; t1 = time.time(); d["R"], d["rig"] = vcb_fit.fit(job, cloth, clip.garment_world_keys[:m], to_ue(d["Y"][:m]), to_ue(clip.body_keys[:m]), clip.loop, st.tick, **kw); d["fit_s"] = d.get("fit_s", 0) + time.time() - t1; d["local"], d["world"] = pose(d, d["R"], d["rig"])

    am = vcb_fit.area(rest, job.garment.tri)[cloth.moving]; gap = lambda x, Y: np.linalg.norm(x - Y, axis=2)[:, cloth.moving] * 100; rms = lambda x: float(np.sqrt((x ** 2 @ am).mean() / am.sum())); names = [c["name"] for c in job.req["clips"]]; clips, todo = [None] * n, []; vcb_fit.Helpers.get()          # the helpers of the bone solve start while the first cloth is simulated
    for k, name in enumerate(names):
        a, b = .02 + .68 * k / n, .02 + .68 * (k + 1) / n; tag = "%s（%d/%d）" % (name, k + 1, n)
        try:
            st.stage(tag + "：准备动作", a, a + .1 * (b - a)); clip = Clip(job, k); st.stage(tag + "：模拟布料", a + .1 * (b - a), b); g, sim = vcb_sim.simulate(job, cloth, clip, st.tick)
            if job.set.get("round", True): st.stage(tag + "：检查袖子", b, b); g, sim["again"] = vcb_round.again(job, cloth, clip, g, st.tick)
            todo.append({"k": k, "name": name, "clip": clip, "sim": sim, "Y": clip.pick(g, cloth.moving), "m": clip.keys - 1 if clip.loop else clip.keys})
        except BakeError as x: clips[k] = {"name": name, "error": str(x)}; print("CLIP FAILED", name, x, flush=True); told()
    info = {"optimised": False}
    for i, d in enumerate(todo): st.stage("%s（%d/%d）：反算骨骼" % (d["name"], d["k"] + 1, n), .70 + .13 * i / len(todo), .70 + .13 * (i + 1) / len(todo)); solve(d)
    if todo and job.set.get("optimise_weights"):
        import vcb_weights as vw
        g, W0 = job.garment, job.garment.W.copy(); cloth.spots = vw.spots(cloth); cloth.cand = vw.candidates(job, cloth, W0); first = [rms(gap(to_sim(g.skin(d["world"])), d["Y"])) for d in todo]; rounds = int(job.set.get("weight_rounds", 6)); steps = rounds * len(todo)
        for r in range(rounds):
            g.set_weights(vw.reweight(job, cloth, W0, [(matrix(d["world"][:d["m"]]), to_ue(d["Y"][:d["m"]])) for d in todo]))
            for i, d in enumerate(todo): st.stage("优化衣服权重（第 %d/%d 轮）：%s" % (r + 1, rounds, d["name"]), .83 + .14 * (r * len(todo) + i) / steps, .83 + .14 * (r * len(todo) + i + 1) / steps); solve(d, start=d["R"], active=d["rig"].active, sweeps=(1,) if r < rounds - 1 else (2, 1, 1))
            print("WEIGHTS round", r + 1, " ".join("%s %.2f" % (d["name"], rms(gap(to_sim(g.skin(d["world"])), d["Y"]))) for d in todo), "cm", flush=True)
        new = np.where(np.abs(g.W - W0).max(1) > 1e-6)[0]; raw = np.where(np.isin(g.raw, new))[0]; top = np.argsort(-g.W[g.raw[raw]], 1)[:, :vw.LIMIT]; w8 = np.round(np.take_along_axis(g.W[g.raw[raw]], top, 1) * 255).astype(int); assert (w8.sum(1) == 255).all(), "weights do not add up"
        np.concatenate([raw[:, None], top, w8], 1).astype("<i4").tofile(os.path.join(path, "weights.bin")); np.save(os.path.join(path, "weights_all.npy"), g.W.astype(np.float32))
        info = {"optimised": True, "points": len(new), "vertices": len(raw), "before_cm": [round(x, 2) for x in first]}; st.data["weights"] = {"file": "weights.bin", "count": len(raw)}
        if len(names) == 1: notes.append("新权重只照着 1 个动作算。要给多个动作共用同一件衣服，请把它们放进同一次烘焙。")
    for i, d in enumerate(todo):
        if job.set.get("worn", True):                                        # last, so that it cannot change the other bones or the weights
            st.stage(d["name"] + "：袖子贴合手臂", .97 + .02 * i / len(todo), .97 + .02 * (i + .8) / len(todo)); t1 = time.time(); m, clip = d["m"], d["clip"]
            d["R"] = vcb_fit.worn(job, cloth, d["world"][:m], to_ue(d["Y"][:m]), to_ue(clip.body_keys[:m]), clip.loop, clip.rate, st.tick, d["R"], d["rig"].active); d["fit_s"] += time.time() - t1; d["local"], d["world"] = pose(d, d["R"], d["rig"])
        if job.set.get("calm", True): d["R"] = vcb_fit.calm(d["R"], d["clip"].body_keys[:d["m"]], d["clip"].rate, d["clip"].loop); d["local"], d["world"] = pose(d, d["R"], d["rig"])
        k, clip, Yk = d["k"], d["clip"], d["Y"]; st.stage(d["name"] + "：检查结果", .97 + .02 * (i + .8) / len(todo), .97 + .02 * (i + 1) / len(todo)); bones = to_sim(job.garment.skin(d["world"])); skinned = clip.garm_keys; e, e0 = gap(bones, Yk), gap(skinned, Yk); ms = lambda x: vcb_check.measure(x, clip.body_keys, tri, job.garment.tri, cloth.moving, skinned, clip.loop, clip.rate)
        loose = job.free[cloth.moving] >= .75; part = lambda q: round(float(np.sqrt((e[:, q] ** 2 @ am[q]).mean() / am[q].sum())), 2) if q.any() else 0.0
        r = {"name": d["name"], "keys": clip.keys, "rate": clip.rate, "loop": clip.loop, "notes": clip.notes, "moving_points": int(cloth.moving.sum()), "solved_bones": len(d["rig"].active), "bone_names": [job.garment.bones[x] for x in d["rig"].active], "sim": d["sim"], "fit_seconds": round(d["fit_s"], 1),
             "error_rms_cm": round(rms(e), 2), "error_p95_cm": round(float(np.percentile(e, 95)), 2), "error_max_cm": round(float(e.max()), 1), "error_worst_key": int(e.mean(1).argmax()), "skinning_rms_cm": round(rms(e0), 2), "error_loose_cm": part(loose), "error_half_cm": part(~loose), "round_gap_cm": round(clip.round_gap, 1), "rest_cloth_edges": rest_edges, "optimised": info["optimised"],
             "edge_ride_cm": round(float(np.linalg.norm((Yk - skinned)[:, near_edge], axis=2).mean(1).max() * 100) if near_edge.any() else 0.0, 1), "skinned": ms(skinned), "cloth": ms(Yk), "bones": ms(bones)}
        main = cloth.areas.main[cloth.moving]; r["regions"] = [{"name": x, "points": int((main == i).sum()), "error_cm": part(main == i)} for i, x in enumerate(cloth.areas.names + ["没有分区的部分"], 0) for i in (i if i < len(cloth.areas.names) else -1,)] if cloth.areas.list else []
        r["remarks"] = verdict(r); d["local"].astype("<f4").tofile(os.path.join(path, "result_%02d.bin" % k)); r["result"] = "result_%02d.bin" % k
        write_cloth(os.path.join(path, "cloth_%02d.bin" % k), job, k, Yk, cloth.moving)
        np.savez_compressed(os.path.join(path, "clip_%02d.npz" % k), garment_cloth=Yk.astype(np.float32), garment_bones=bones.astype(np.float32), garment_skinned=skinned.astype(np.float32), body_pos=clip.body_keys.astype(np.float32), garment_tris=job.garment.tri, body_tris=tri, moving=cloth.moving, free=job.free, bind=rest, body_bind=to_sim(job.body.p), rate=clip.rate, rotations=d["R"], active=d["rig"].active)
        clips[k] = r; print("CLIP", json.dumps({x: r[x] for x in r if x != "bone_names"}, ensure_ascii=False), flush=True); told()
    rep = {"seconds": round(time.time() - t0, 1), "settings": job.set, "character": job.req["character"].get("asset", ""), "garment": job.req["garment"].get("asset", ""), "notes": notes, "pieces": cloth.pieces, "cloth": cloth.info, "bind_gap_cm_deg": job.bind_gap, "weights": info, "clips": clips}
    json.dump(rep, open(os.path.join(path, "report.json"), "w", encoding="utf-8"), ensure_ascii=False, indent=1)
    from vcb_report import html
    open(os.path.join(path, "report.html"), "w", encoding="utf-8").write(html(rep)); good = [c for c in clips if "error" not in c]
    st.data.update(state="done" if good else "failed", stage="完成", progress=1.0, notes=notes, error="" if good else "；".join(c["error"] for c in clips)); st.write(True); print("DONE %.0fs" % (time.time() - t0), flush=True)


def main():
    a = argparse.ArgumentParser(); a.add_argument("--job", required=True); path = os.path.abspath(a.parse_args().job)
    log = open(os.path.join(path, "log.txt"), "a", encoding="utf-8", buffering=1); sys.stdout = sys.stderr = log                  # started without a console window
    os.environ.setdefault("WARP_CACHE_PATH", os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(sys.executable))), "warp_cache")); sys.dont_write_bytecode = True; st = Status(path)
    try: run(path, st); return 0
    except Cancelled: st.data.update(state="cancelled", stage="已取消"); st.write(True); return 2
    except Exception as x:
        traceback.print_exc(); mine = type(x).__name__ == "BakeError"
        st.data.update(state="failed", stage="失败", error=str(x) if mine else "%s: %s（详细信息见任务文件夹里的 log.txt）" % (type(x).__name__, x)); st.write(True); return 1


if __name__ == "__main__": sys.exit(main())
