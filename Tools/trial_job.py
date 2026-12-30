"""Quick look at the cloth while tuning: a few keys of one action, only the simulation, no bones and no weights.   python trial_job.py --job <folder>

Reads   request.json, character.bin, garment.bin, clip_00.bin (only the keys that are wanted)
Writes  status.json, cloth_00.bin (the simulated points at the keys, shown by the editor)
The rules are those of the bake (vcb_sim). Quality "draft" only takes fewer and larger steps: good for weight, stiffness, drag; not for judging what goes through what."""
import os, sys, time
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import bake_job

DRAFT = dict(iterations=4, sub=(3, 6), mm=8.0, mm_far=24.0)


def run(path, st):
    t0 = time.time(); st.stage("启动计算程序", 0, .05)
    import warp as wp
    wp.config.quiet = True; wp.init()
    if wp.is_cuda_available(): wp.set_device("cuda:0")
    import vcb_check, vcb_round, vcb_sim
    from vcb_io import Clip, Job, outward, to_sim
    import vcb_io
    vcb_sim.QUALITY["draft"] = DRAFT; wp.load_module(vcb_check, device="cpu"); st.stage("准备动作", .05, .1); job = Job(path)
    if job.set["quality"] == "draft": vcb_io.PRE_BLEND, vcb_io.PRE_HOLD = .5, .25                       # half the run-up; no worse at this accuracy
    cloth = vcb_sim.Cloth(job, outward(to_sim(job.body.p), job.body.tri)); clip = Clip(job, 0); st.stage("模拟布料", .1, .99); g, sim = vcb_sim.simulate(job, cloth, clip, st.tick)
    if job.set.get("round", True): st.stage("检查袖子", .99, .99); g, _ = vcb_round.again(job, cloth, clip, g, st.tick)
    bake_job.write_cloth(os.path.join(path, "cloth_00.bin"), job, 0, clip.pick(g, cloth.moving), cloth.moving)
    st.data.update(state="done", stage="完成", progress=1.0, seconds=round(time.time() - t0, 1)); st.write(True); print("DONE %.0fs, simulation %.0fs, %d keys" % (time.time() - t0, sim["seconds"], clip.keys), flush=True)


if __name__ == "__main__": bake_job.run = run; sys.exit(bake_job.main())
