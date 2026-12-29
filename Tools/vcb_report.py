"""report.json -> a page a person can read."""
from html import escape as E

CSS = """body{font:15px/1.6 "Microsoft YaHei UI","Segoe UI",sans-serif;color:#1d1f23;background:#fff;max-width:980px;margin:32px auto;padding:0 20px}h1{font-size:22px;margin:0 0 4px}h2{font-size:18px;margin:32px 0 8px}
p{margin:6px 0}table{border-collapse:collapse;width:100%;margin:10px 0}th,td{border-bottom:1px solid #d9dce1;padding:6px 10px;text-align:right;font-variant-numeric:tabular-nums}th:first-child,td:first-child{text-align:left}th{font-weight:600}
.note{background:#fff6df;border:1px solid #ecd69b;padding:8px 12px;border-radius:6px;margin:6px 0}.bad{background:#fdeaea;border-color:#eab5b5}.dim{color:#5c626b}"""
ROWS = [("进到身体里的点（平均每帧）", "inside_mean"), ("进到身体里的点（最多一帧）", "inside_max"), ("最深进去 cm", "deepest_cm"), ("穿过身体的布边（平均每帧）", "body_edges_mean"), ("布穿布的边（平均每帧）", "cloth_edges_mean"), ("抖动平均 cm", "shake_mean_cm"), ("抖动最厉害的 1% cm", "shake_p99_cm")]


NAMES = {"density": "重量", "stretch": "拉伸硬度", "bend": "弯曲硬度", "damping": "布料阻尼", "drag": "空气阻力", "hold": "牵引强度", "slack": "松动范围 cm", "fixed_below": "固定程度（比例）", "float_root": "第一节放松（比例）", "float_next": "第二节放松（比例）", "smooth": "骨骼平滑"}


def html(r):
    h = ["<!DOCTYPE html><html lang='zh'><meta charset='utf-8'><title>布料顶点烘焙报告</title><style>%s</style><h1>布料顶点烘焙报告</h1>" % CSS, "<p class='dim'>角色 %s<br>衣服 %s<br>总用时 %.0f 秒</p>" % (E(r["character"]), E(r["garment"]), r["seconds"])]
    h += ["<div class='note'>%s</div>" % E(n) for n in r["notes"]]
    w = r.get("weights") or {}; good = [c for c in r["clips"] if "error" not in c]
    if w.get("optimised"): h.append("<p>优化了衣服副本上 %d 个点的权重。优化前后的骨骼误差：%s。原来的衣服没有改；这些新动画只能配这件副本用，新权重只对这次一起烘焙的动画负责。</p>" % (w["points"], "；".join("%s %.2f → %.2f cm" % (E(c["name"]), b, c["error_rms_cm"]) for c, b in zip(good, w["before_cm"]))))
    for c in r["clips"]:
        h.append("<h2>%s</h2>" % E(c["name"]))
        if "error" in c: h.append("<div class='note bad'>没有生成：%s</div>" % E(c["error"])); continue
        h += ["<div class='note'>%s</div>" % E(n) for n in c["remarks"] + c["notes"]] or ["<p>没有发现明显问题，仍建议在 UE 里看一遍。</p>"]
        h.append("<p>%d 帧，%g 帧/秒，%s。会动的布料点 %d 个，反算了 %d 根骨骼。</p>" % (c["keys"], c["rate"], "循环" if c["loop"] else "单次", c["moving_points"], c["solved_bones"]))
        h.append("<p>骨骼和布料的平均误差 <b>%.2f cm</b>（95%% 的点在 %.2f cm 以内，最大 %.1f cm，最差是第 %d 帧）；其中自由部分 %.2f cm，半固定部分 %.2f cm。只用原始蒙皮的话误差是 %.2f cm。</p>" % (c["error_rms_cm"], c["error_p95_cm"], c["error_max_cm"], c["error_worst_key"], c["error_loose_cm"], c["error_half_cm"], c["skinning_rms_cm"]))
        h.append("<table><tr><th></th><th>原始蒙皮</th><th>布料模拟</th><th>骨骼结果</th></tr>" + "".join("<tr><td>%s</td>%s</tr>" % (n, "".join("<td>%g</td>" % c[k][key] for k in ("skinned", "cloth", "bones"))) for n, key in ROWS) + "</table>")
        h.append("<p class='dim'>初始姿势里布穿布的边：%d。模拟 %.0f 秒，反算 %.0f 秒。固定和自由交界处最大平均位移 %.1f cm。</p>" % (c["rest_cloth_edges"], c["sim"]["seconds"], c["fit_seconds"], c["edge_ride_cm"]))
    s = dict(r["settings"]); areas = s.pop("regions", None) or []
    if areas:
        keys = [k for k in NAMES if any(k in a["set"] for a in areas)]; h.append("<h2>区域</h2><p>没有数字的格子用下面“本次参数”里的值。</p><table><tr><th></th><th>骨骼链</th>%s%s</tr>" % ("".join("<th>%s</th>" % NAMES[k] for k in keys), "".join("<th>%s 误差 cm</th>" % E(c["name"]) for c in good)))
        for i, a in enumerate(areas): h.append("<tr><td>%s</td><td>%d</td>%s%s</tr>" % (E(a["name"]), len(a["chains"]), "".join("<td>%s</td>" % ("%g" % a["set"][k] if k in a["set"] else "") for k in keys), "".join("<td>%.2f</td>" % c["regions"][i]["error_cm"] for c in good)))
        h.append("</table>")
    h.append("<h2>本次参数</h2><table>" + "".join("<tr><td>%s</td><td>%s</td></tr>" % (E(str(k)), E(str(v))) for k, v in s.items()) + "</table></html>"); return "".join(h)
