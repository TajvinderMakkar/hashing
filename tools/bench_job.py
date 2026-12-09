"""End-to-end job benchmark: drives hashvault_engine --rpc like the app does and times a
file_hash job (walk, open, hash, SQLite records, progress events) from job.start to the
"completed" state.

usage: python tools/bench_job.py <hashvault_engine.exe> [--files N] [--size BYTES] [--algos sha256,md5]

Files are written to a fresh temporary folder (read back from the Windows file cache, so this
measures the engine, not the drive). A second run with the hash cache enabled shows the cost
of re-hashing an unchanged folder.
"""
import argparse
import json
import os
import shutil
import subprocess
import tempfile
import time


def run_job(engine, data_dir, folder, algos, use_cache, history=True):
    p = subprocess.Popen([engine, "--rpc", "--data-dir", data_dir], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL, bufsize=0)

    def send(i, method, params):
        p.stdin.write((json.dumps({"jsonrpc": "2.0", "id": i, "method": method, "params": params}) + "\n").encode())

    def read():
        line = p.stdout.readline()
        if not line:
            raise RuntimeError("engine exited")
        return json.loads(line)

    while read().get("method") != "engine.ready":
        pass
    t0 = time.perf_counter()
    send(1, "job.start", {"kind": "file_hash", "params": {"inputs": [folder], "algorithms": algos, "useCache": use_cache, "compareWithHistory": history}})
    job_id = None
    while True:
        m = read()
        if m.get("id") == 1:
            if "error" in m:
                raise RuntimeError(m["error"])
            job_id = m["result"]["id"]
        elif m.get("method") == "job.state" and m["params"].get("id") == job_id and m["params"].get("state") in (
                "completed", "failed", "cancelled"):
            state = m["params"]["state"]
            break
    elapsed = time.perf_counter() - t0
    send(2, "job.get", {"jobId": job_id})
    while True:
        m = read()
        if m.get("id") == 2:
            job = m["result"]
            break
    send(3, "engine.shutdown", {})
    p.wait(timeout=30)
    return elapsed, state, job


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("engine", nargs="+", help="one engine, or several to compare on the same files")
    ap.add_argument("--files", type=int, default=10000)
    ap.add_argument("--size", type=int, default=16384)
    ap.add_argument("--algos", default="sha256")
    ap.add_argument("--variants", action="store_true", help="also time without cache and without history comparison")
    ap.add_argument("--rounds", type=int, default=1, help="repeat every run, alternating engines")
    a = ap.parse_args()
    engines = [os.path.abspath(e) for e in a.engine]
    work = tempfile.mkdtemp(prefix="hv-jobbench-")
    try:
        folder = os.path.join(work, "files")
        os.makedirs(folder)
        block = os.urandom(max(a.size, 1))
        for i in range(a.files):
            sub = os.path.join(folder, f"d{i // 1000:03d}")
            os.makedirs(sub, exist_ok=True)
            with open(os.path.join(sub, f"f{i:06d}.bin"), "wb") as f:
                f.write(block[: a.size] if i % 2 else block[: a.size][::-1])
        algos = a.algos.split(",")
        data = os.path.join(work, "data")
        total = a.files * a.size
        runs = [("first run", True, True, data), ("unchanged, cache on", True, True, data)]
        if a.variants:
            runs += [("no cache, no history", False, False, data + "2"), ("no cache, history", False, True, data + "3"),
                     ("cache, no history", True, False, data + "4")]
        for rnd in range(a.rounds):
            for label, cache, hist, ddir in runs[1:] if rnd else runs:
                for ei, engine in enumerate(engines):
                    # Each engine keeps its own database so cache and history stay comparable.
                    t, state, job = run_job(engine, f"{ddir}-e{ei}", folder, algos, cache, hist)
                    done = job.get("filesDone", job.get("files_done", a.files))
                    eng = (job.get("finishedUtc") or 0) - (job.get("startedUtc") or 0)
                    tag = f"[{os.path.basename(engine)}] " if len(engines) > 1 else ""
                    print(f"{tag}{label:22s} engine {eng / 1000:6.2f} s | {state:9s} {a.files} files x {a.size} B, "
                          f"{'+'.join(algos)}: {t:7.2f} s  {a.files / t:9.0f} files/s  {total / t / 2**20:8.1f} MiB/s  "
                          f"(done {done})", flush=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
