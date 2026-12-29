"""Areas of a garment with their own settings. An area is a list of bone chains, each named by its first bone. The garment stays one cloth in one simulation: the areas
still collide with each other, only the numbers differ from place to place. A point that hangs on chains of two areas gets a mix, in the proportion of its weights.

settings.regions = [{"name": .., "chains": [first bone, ..], "set": {key: value, ..}}, ..]; what is not in "set" comes from the garment."""
import numpy as np


class Regions:
    def __init__(s, job):
        from vcb_io import BakeError
        g = job.garment; J = len(g.bones); s.list = job.set.get("regions") or []; s.names = [r["name"] for r in s.list]; at = {n.lower(): i for i, n in enumerate(g.bones)}; s.root = np.arange(J); s.bone = np.full(J, -1)
        for i, p in enumerate(g.parent):
            if job.depth[i] > 0: s.root[i] = s.root[p]
        for r, x in enumerate(s.list):
            for n in x["chains"]:
                i = at.get(n.lower(), -1)
                if i < 0 or job.depth[i] != 0: raise BakeError("区域“%s”里的骨骼链 %s 在这件衣服上找不到，请重新点一次“自动分区”。" % (x["name"], n))
                if s.bone[i] >= 0: raise BakeError("骨骼链 %s 同时放进了两个区域：“%s”和“%s”。" % (n, s.names[s.bone[i]], x["name"]))
                s.bone[(s.root == i) & (job.depth >= 0)] = r
        own = np.where(job.depth >= 0, 1., 0.); w = g.W @ own; s.share = np.stack([g.W @ (s.bone == r).astype(float) for r in range(len(s.list))], 1) if s.list else np.zeros((len(g.p), 0)); s.share /= np.maximum(w, 1e-9)[:, None]; s.share[w < 1e-6] = 0
        s.owned = w > 1e-6; s.main = np.where(s.share.max(1, initial=0) > .5, s.share.argmax(1) if s.list else 0, -1)        # area a point is counted in, -1 = the rest of the garment

    def has(s, key): return any(key in r["set"] for r in s.list)

    def mix(s, key, base, share):
        """base + what the areas change. Written as a difference, so that an area with the garment's own value changes nothing at all."""
        out = np.zeros(len(share)) + base
        for r, x in enumerate(s.list):
            if key in x["set"]: out = out + share[:, r] * (float(x["set"][key]) - base)
        return out

    def points(s, key, base): return s.mix(key, base, s.share)

    def bones(s, key, base):
        out = np.full(len(s.bone), float(base))
        for r, x in enumerate(s.list):
            if key in x["set"]: out[s.bone == r] = float(x["set"][key])
        return out


def across(value, base, owned, elements):
    """Value per triangle or edge: the mean of its points; points that belong to the body alone do not count."""
    k = owned[elements].astype(float); n = k.sum(1); return np.where(n > 0, base + ((value[elements] - base) * k).sum(1) / np.maximum(n, 1), base)
