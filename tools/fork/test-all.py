"""Build and run every test the toolkit has: each standalone CMake project
under tests/ (and tools/nv2a_replay) on its own, then pytest tools/.

    python tools/fork/test-all.py [-j N] [--slots N] [--out DIR] [--vulkan DIR] [--imgui DIR] [project ...]

Run it before pushing integration (FORK.md, "Working rules"): the root
build covers two of these projects, so a link break in the others (a stub
a test lacks) goes unseen until someone builds that test by hand.

Needs cmake, ctest and a C compiler on PATH (on Windows, a developer
prompt); Ninja when it is on PATH. Each project builds in
<out>/<name>, below-normal priority. Projects that refuse this host on
purpose (POSIX-only, a mingw objdump) are listed and not counted.
Exit status 1 when anything else fails to configure, build or pass.

Three steps, none overlapping the next: every project is built, then every
test is run, then the timed tests alone. While testing, the projects share
one count of slots (--slots, default one per logical CPU): a project's ctest
takes as many as it runs tests at once, and waits until they are free.

What each run leaves in <out>, so a slow or failed test can be explained
afterwards rather than reproduced:
  run.txt           when, which commit, which machine, GPU and driver
  timings.csv       every test: status, seconds, start and end (seconds from
                    the run's start), how many tests ran beside it
  timings-history.csv  the same rows from every run, kept
  slow.txt          tests far slower than their usual (history: at least 3
                    earlier runs), with the tests beside them and the GPU and
                    CPU during them; also printed
  gpu.csv, cpu.csv  sampled every 0.5 s / 1 s through the whole run
                    (nvidia-smi, typeperf; skipped where missing)
  <project>/ctest.log  ctest -V: every test's own output, each line with
                    its time from the run's start
  kept/<when>/      a run with a failure or a slow test keeps the files
                    above, and its projects' logs, here
"""
import argparse
import atexit
import concurrent.futures
import contextlib
import csv
import datetime
import glob
import importlib.util
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import threading
import time

T0 = time.time()

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# A project's own FATAL_ERROR with one of these means "not on this host".
REFUSALS = ("POSIX", "needs an objdump")
# Per-project options: the d3d8 consumer's default mode is POSIX-only.
EXTRA = {"cmake_d3d8_consumer": ["-DXBOXRECOMP_D3D8_TEST_MODE=EXTERNAL"] if os.name == "nt" else []}
# Built inside the toolkit's own build (src/d3d adds it), not on its own.
NOT_STANDALONE = {"d3d8_smoke"}
# Tests that judge the kernel by how fast threads wake: run one at a time
# once everything else is done.
# cpu_one's settle check ("the set waited for its waiter to come back")
# failed 1 run in 24 with 24 copies at once on 16 cores, the same before
# and after stage 8: the 3 ms catch moves the CPU on during the settle.
# vblank_ack's DPC checks allow 20 ms of wall time: 5 runs in 10 failed
# beside 16 busy processes on 16 cores, none in 10 alone.
# host_timer_until's wake checks allow 100 ms (400 of them) and more: never
# seen to fail beside the rest, and here as a test of the same kind.
# kernel_tick_count reads the tick in a spin for 50 ms and wants 25 values:
# 1 run in 5 failed with every project's tests at once, none in 20 alone.
TIMED = {"cpu_one", "host_timer_until", "vblank_ack", "kernel_tick_count"}
# Tests that keep their compiled pipelines in a file of their own
# (RECOMP_NV2A_VK_PIPELINE_CACHE) run once untimed first wherever that file
# is missing or older than the test exe: with no pipelines anywhere,
# test_combiners compiles for 31 s; from its file, 0.7 s.
# Tests at once, where fewer than its count is better. nv2a_vk: one GPU;
# its slowest tests (test_scale, test_late) wait on it some 7,500 times each,
# 5 s alone, ~11 s four at once, 34-60+ s beside the other projects' builds.
TEST_JOBS = {"nv2a_vk": 4}
# At most this many for any other project, so one cannot hold every slot.
MOST = 8
PYTEST_WORKERS = 8

ap = argparse.ArgumentParser()
ap.add_argument("projects", nargs="*")
ap.add_argument("--out", default=os.path.join(ROOT, "build", "tests"))
ap.add_argument("--vulkan", default=os.path.join(ROOT, "..", "deps", "vulkan", "include"),
                help="Vulkan headers, for the renderer's tests and the replay")
ap.add_argument("--imgui", default=os.path.join(ROOT, "..", "deps", "imgui"),
                help="Dear ImGui, for the menu and panel code paths")
ap.add_argument("--no-pytest", action="store_true")
ap.add_argument("-j", "--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2),
                help="projects built at once (default: half the cores)")
ap.add_argument("--slots", type=int, default=os.cpu_count() or 2,
                help="tests running at once, all projects together (default: the cores)")
args = ap.parse_args()

projects = sorted(os.path.dirname(p) for p in glob.glob(os.path.join(ROOT, "tests", "*", "CMakeLists.txt")))
projects.append(os.path.join(ROOT, "tools", "nv2a_replay"))
if args.projects:
    projects = [p for p in projects if os.path.basename(p) in args.projects]
projects = [p for p in projects if os.path.basename(p) not in NOT_STANDALONE]
os.makedirs(args.out, exist_ok=True)

LOW = 0x00004000 if os.name == "nt" else 0
gen = ["-G", "Ninja"] if shutil.which("ninja") else []
opts = ["-DCMAKE_BUILD_TYPE=Release"]
if os.path.isdir(args.vulkan):
    opts += ["-DXBOXRECOMP_NV2A_VK=ON", f"-DXBOXRECOMP_VULKAN_INCLUDE={os.path.abspath(args.vulkan)}"]
if os.path.isdir(args.imgui):
    opts += [f"-DXBOXRECOMP_IMGUI={os.path.abspath(args.imgui)}"]


spent = {}                                      # log path: seconds


class Slots:
    """A count shared by every project's tests: take(n) waits until n are free."""

    def __init__(self, n):
        self.free, self.most, self.cv = n, 0, threading.Condition()
        self.n = n

    @contextlib.contextmanager
    def take(self, n):
        n = min(n, self.n)
        with self.cv:
            self.cv.wait_for(lambda: self.free >= n)
            self.free -= n
            self.most = max(self.most, self.n - self.free)
        try:
            yield n
        finally:
            with self.cv:
                self.free += n
                self.cv.notify_all()


slots = Slots(max(1, args.slots))


def run(cmd, log):
    t = time.time()
    with open(log, "w", encoding="utf-8", errors="replace") as f:
        try:
            return subprocess.run(cmd, cwd=ROOT, stdout=f, stderr=subprocess.STDOUT,
                                  creationflags=LOW, timeout=1800).returncode
        except subprocess.TimeoutExpired:
            return "timeout"
        finally:
            spent[log] = time.time() - t


def refusal(log):
    lines = open(log, encoding="utf-8", errors="replace").read().splitlines()
    for i, ln in enumerate(lines):
        if ln.startswith("CMake Error at CMakeLists.txt:"):
            why = " ".join(x.strip() for x in lines[i + 1:i + 4] if x.strip())
            if any(w in why for w in REFUSALS):
                return why[:160]
    return ""


def first(log, words):
    for ln in open(log, encoding="utf-8", errors="replace"):
        if any(w in ln for w in words):
            return STAMP.sub("", ln).strip()[:160]
    return ""


STAMP = re.compile(r"^ *\d+\.\d{3} ")              # the time ctest() puts on each line
START = re.compile(r"^\s*Start\s+(\d+): (\S+)")
END = re.compile(r"Test\s+#(\d+): (\S+) [ .]*(?:\*\*\*)?(.+?)\s+([\d.]+) sec")
records, records_lock = [], threading.Lock()   # one dict per test run


def tests_of(name):
    b = os.path.join(args.out, name, "build")
    try:
        return json.loads(subprocess.run(
            ["ctest", "--test-dir", b, "-C", "Release", "--show-only=json-v1"],
            cwd=ROOT, capture_output=True, text=True).stdout)["tests"]
    except (ValueError, KeyError):
        return []


CTEST_LIMIT = 1800                              # seconds for one project's whole ctest


def kill_tree(p):
    """p and every process it started: its tests hold the output pipe open,
    so killing ctest alone leaves the reader waiting on them."""
    if os.name == "nt":
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        import signal
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except OSError:
            pass


def ctest(name, jobs, phase="tests"):
    """A project's ctest, verbose, each line stamped as it comes: a test's
    start and end are when ctest says so."""
    b = os.path.join(args.out, name)
    log = os.path.join(b, "ctest.log")
    t = time.time()
    began = {}
    with open(log, "w", encoding="utf-8", errors="replace") as f:
        p = subprocess.Popen(["ctest", "--test-dir", os.path.join(b, "build"), "-C", "Release",
                              "-V", "--timeout", "60", "-j", str(jobs)],
                             cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             encoding="utf-8", errors="replace", bufsize=1, creationflags=LOW,
                             start_new_session=os.name != "nt")
        fired = threading.Event()
        killer = threading.Timer(CTEST_LIMIT, lambda: (fired.set(), kill_tree(p)))
        killer.start()
        for ln in p.stdout:
            now = time.time() - T0
            f.write(f"{now:9.3f} {ln}")
            m = START.match(ln)
            if m:
                began[m.group(1)] = now
                continue
            m = END.search(ln)
            if m:
                with records_lock:
                    records.append({"project": name, "test": m.group(2), "status": m.group(3).strip("* "),
                                    "seconds": float(m.group(4)), "start": began.get(m.group(1), now),
                                    "end": now, "phase": phase})
        code = p.wait()
        killer.cancel()
        if fired.is_set():
            f.write(f"test-all: ctest and its tests killed after {CTEST_LIMIT} s\n")
            code = code or 1
    spent[log] = time.time() - t
    if code != 0:
        return [f"{name}: ctest: {first(log, ('tests passed',))} (see {log})"]
    return []


def build(p):
    """Configure and build one project: (name, built, refusal, failures)."""
    name = os.path.basename(p)
    b = os.path.join(args.out, name)
    os.makedirs(b, exist_ok=True)
    log = os.path.join(b, "configure.log")
    if run(["cmake", "-S", p, "-B", os.path.join(b, "build")] + gen + opts + EXTRA.get(name, []), log) != 0:
        why = refusal(log)
        return name, False, why, [] if why else [f"{name}: configure: {first(log, ('Error', 'error'))}"]
    log = os.path.join(b, "build.log")
    cmd = ["cmake", "--build", os.path.join(b, "build"), "--config", "Release"]
    if gen:
        cmd += ["--", "-k", "0", "-j", str(per_job)]
    if run(cmd, log) != 0:
        return name, False, "", [f"{name}: build: {first(log, ('error', 'Error'))}"]
    return name, True, "", []


def stale(test):
    """The environment to run a test with, if its pipeline file is missing or
    older than its exe; else None."""
    props = {p["name"]: p["value"] for p in test.get("properties", [])}
    env = dict(e.split("=", 1) for e in props.get("ENVIRONMENT", []))
    cache, cmd = env.get("RECOMP_NV2A_VK_PIPELINE_CACHE"), test.get("command")
    if not cache or not cmd:
        return None
    try:
        if os.path.getmtime(cache) >= os.path.getmtime(cmd[0]):
            return None
    except OSError:
        pass
    return dict(os.environ, **env)


def warm(name, jobs):
    """The tests whose pipeline files are stale, once, untimed, their results
    ignored: only the files they write matter."""
    log = os.path.join(args.out, name, "warm.log")
    t = time.time()
    todo = [(x, e) for x in tests_of(name) for e in [stale(x)] if e]
    if not todo:
        return

    def go(item):
        x, env = item
        try:
            return subprocess.run(x["command"], cwd=ROOT, env=env, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL, creationflags=LOW,
                                  timeout=600).returncode
        except subprocess.TimeoutExpired:
            return "timeout"

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        codes = list(pool.map(go, todo))
    spent[log] = time.time() - t
    with open(log, "w") as f:
        f.write(f"{len(codes)} tests with stale pipeline files run once, untimed, in "
                f"{spent[log]:.1f} s; {sum(c != 0 for c in codes)} did not exit 0 (not counted)\n")


def test(name, width):
    """A built project's tests, holding `width` slots."""
    with slots.take(width) as n:
        warm(name, n)
        return name, ctest(name, n)


def pytest():
    log = os.path.join(args.out, "pytest.log")
    # Workers with pytest-xdist (pip install pytest-xdist); one at a time without.
    xdist = importlib.util.find_spec("xdist") is not None
    with slots.take(PYTEST_WORKERS if xdist else 1) as n:
        side = ["-n", str(n)] if xdist else []
        if run([sys.executable, "-m", "pytest", os.path.join(ROOT, "tools"), "-q", "-p", "no:cacheprovider",
                "--durations=0"] + side, log) != 0:
            return "pytest", [f"pytest: {first(log, (' failed',))} (see {log})"]
    return "pytest", []


def sampler(cmd):
    """A program that samples the machine until the run ends, or None."""
    if not shutil.which(cmd[0]):
        return None
    try:
        return subprocess.Popen(cmd, cwd=args.out, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                creationflags=LOW)
    except OSError:
        return None


def query(cmd):
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=30).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""


GPU_CSV, CPU_CSV = os.path.join(args.out, "gpu.csv"), os.path.join(args.out, "cpu.csv")
samplers = [s for s in (
    sampler(["nvidia-smi", "--query-gpu=timestamp,pstate,clocks.gr,clocks.mem,utilization.gpu,"
             "utilization.memory,temperature.gpu,power.draw", "--format=csv,nounits",
             "-lms", "500", "-f", GPU_CSV]),
    sampler(["typeperf", r"\Processor(_Total)\% Processor Time", r"\System\Processor Queue Length",
             "-si", "1", "-o", CPU_CSV, "-y"]) if os.name == "nt" else None) if s]


def stop_samplers():
    """Ended however the run ends: Ctrl+C or an error included."""
    for s in samplers:
        if s.poll() is None:
            s.terminate()
    for s in samplers:
        try:
            s.wait(10)
        except subprocess.TimeoutExpired:
            s.kill()


atexit.register(stop_samplers)
with open(os.path.join(args.out, "run.txt"), "w") as f:
    f.write(f"started {datetime.datetime.fromtimestamp(T0).isoformat(timespec='seconds')}\n"
            f"commit {query(['git', '-C', ROOT, 'rev-parse', 'HEAD'])}\n"
            f"command {' '.join(sys.argv)}\n"
            f"cpus {os.cpu_count()}, slots {args.slots}, build jobs {args.jobs}\n"
            f"gpu {query(['nvidia-smi', '--query-gpu=name,driver_version,pstate', '--format=csv,noheader'])}\n"
            f"ctest {query(['ctest', '--version']).splitlines()[0] if query(['ctest', '--version']) else ''}\n")

# Building: a configure uses one core, so one project at a time leaves most
# of the machine idle. Each build gets its share of the cores.
jobs = max(1, args.jobs)
per_job = max(2, (os.cpu_count() or 2) // jobs)
failed, refused, built = [], [], []
t0 = T0
with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
    for f in concurrent.futures.as_completed([pool.submit(build, p) for p in projects]):
        name, ok, why, fails = f.result()
        if why:
            refused.append(f"{name}: {why}")
            print(f"{name}: refuses", flush=True)
        elif not ok:
            print(f"{name}: FAIL", flush=True)
        failed += fails
        if ok:
            built.append(name)
t_built = time.time()

# Testing: the longest first, every project's tests within the slots.
width = {}
for name in built:
    if name not in TIMED:
        n = len(tests_of(name))
        width[name] = TEST_JOBS.get(name, max(1, min(n, MOST)))
order = sorted(width, key=lambda n: (n not in TEST_JOBS, -width[n], n))
passed = 0
with concurrent.futures.ThreadPoolExecutor(len(order) + 1) as pool:
    work = [pool.submit(test, n, width[n]) for n in order]
    if not args.no_pytest:
        work.insert(1, pool.submit(pytest))
    for f in concurrent.futures.as_completed(work):
        name, fails = f.result()
        failed += fails
        if name != "pytest":
            passed += not fails
            print(f"{name}: {'ok' if not fails else 'FAIL'}", flush=True)
t_tested = time.time()

# The timed tests alone, one test at a time, on an otherwise quiet machine.
for name in sorted(n for n in built if n in TIMED):
    fails = ctest(name, 1, "alone")
    failed += fails
    passed += not fails
    print(f"{name} (alone): {'ok' if not fails else 'FAIL'}", flush=True)

# Where the time went: the slowest steps, so the next speed-up is measured.
steps = sorted(spent.items(), key=lambda kv: -kv[1])
with open(os.path.join(args.out, "times.txt"), "w") as f:
    for log, t in steps:
        f.write(f"{t:7.1f} s  {os.path.relpath(log, args.out)}\n")
print(f"building {t_built - t0:.0f} s, testing {t_tested - t_built:.0f} s "
      f"(at most {slots.most} of {slots.n} slots), alone {time.time() - t_tested:.0f} s")

stop_samplers()                                 # before their files are read


def stamped(path, fmt, col):
    """Rows of a sampler's CSV with their time from the run's start."""
    rows = []
    try:
        with open(path, newline="", encoding="utf-8", errors="replace") as f:
            for r in csv.reader(f):
                try:
                    at = datetime.datetime.strptime(r[col].strip(), fmt).timestamp() - T0
                except (ValueError, IndexError):
                    continue
                rows.append((at, [x.strip() for x in r]))
    except OSError:
        pass
    return rows


gpu = stamped(GPU_CSV, "%Y/%m/%d %H:%M:%S.%f", 0)  # timestamp, pstate, gr MHz, mem MHz, gpu %, mem %, C, W
cpu = stamped(CPU_CSV, "%m/%d/%Y %H:%M:%S.%f", 0)  # time, cpu %, queue length


def during(rows, a, b):
    return [r for at, r in rows if a - 0.5 <= at <= b + 0.5]


def machine(a, b):
    """The GPU and CPU while a test ran, in a line."""
    out = []
    g = during(gpu, a, b)
    if g:
        try:
            out.append(f"GPU {'/'.join(sorted({r[1] for r in g}))} {min(int(r[2]) for r in g)}-"
                       f"{max(int(r[2]) for r in g)} MHz, busy {min(int(r[4]) for r in g)}-"
                       f"{max(int(r[4]) for r in g)} %")
        except (ValueError, IndexError):
            pass
    c = during(cpu, a, b)
    if c:
        try:
            out.append(f"CPU {statistics.mean(float(r[1]) for r in c):.0f} % mean, queue up to "
                       f"{max(float(r[2]) for r in c):.0f}")
        except (ValueError, IndexError, statistics.StatisticsError):
            pass
    return "; ".join(out) or "no samples"


# Every test of this run, with how many ran beside it.
for r in records:
    r["beside"] = [o for o in records if o is not r and o["start"] < r["end"] and o["end"] > r["start"]]
run_id = datetime.datetime.fromtimestamp(T0).isoformat(timespec="seconds")
fields = ["run", "project", "test", "status", "seconds", "start", "end", "beside", "phase"]
rows = [{"run": run_id, **{k: r[k] for k in ("project", "test", "status", "phase")},
         "seconds": f"{r['seconds']:.2f}", "start": f"{r['start']:.3f}", "end": f"{r['end']:.3f}",
         "beside": len(r["beside"])} for r in sorted(records, key=lambda r: r["start"])]
with open(os.path.join(args.out, "timings.csv"), "w", newline="") as f:
    w = csv.DictWriter(f, fields)
    w.writeheader()
    w.writerows(rows)

# Far slower than usual: more than 3 times the median of earlier runs, and 5 s more.
history = os.path.join(args.out, "timings-history.csv")
usual = {}
if os.path.isfile(history):
    with open(history, newline="") as f:
        for h in csv.DictReader(f):
            if h.get("status") == "Passed":
                usual.setdefault((h["project"], h["test"]), []).append(float(h["seconds"]))
new = not os.path.isfile(history)
with open(history, "a", newline="") as f:
    w = csv.DictWriter(f, fields)
    if new:
        w.writeheader()
    w.writerows(rows)

report, kept_projects = [], set()
for r in sorted(records, key=lambda r: -r["seconds"]):
    seen = usual.get((r["project"], r["test"]), [])
    med = statistics.median(seen) if len(seen) >= 3 else None
    if r["status"] not in ("Passed", "Skipped") or (med is not None and r["seconds"] > max(3 * med, med + 5)):
        kept_projects.add(r["project"])
        names = sorted(f"{o['project']}:{o['test']}" for o in r["beside"])
        report.append(f"{r['project']}:{r['test']} {r['status']} {r['seconds']:.1f} s"
                      + (f" (usual {med:.1f} s over {len(seen)} runs)" if med is not None else "")
                      + f", from {r['start']:.1f} to {r['end']:.1f} s\n"
                      f"    {machine(r['start'], r['end'])}\n"
                      f"    beside it ({len(names)}): {', '.join(names[:20])}"
                      + (" ..." if len(names) > 20 else ""))
with open(os.path.join(args.out, "slow.txt"), "w") as f:
    f.write("\n".join(report) + "\n" if report else "none\n")
# The next run writes over these: a run with something to explain keeps them.
kept = ""
if report or failed:
    kept = os.path.join(args.out, "kept", run_id.replace(":", "-"))
    os.makedirs(kept, exist_ok=True)
    for name in ("run.txt", "timings.csv", "slow.txt", "gpu.csv", "cpu.csv", "times.txt", "pytest.log"):
        if os.path.isfile(os.path.join(args.out, name)):
            shutil.copy2(os.path.join(args.out, name), kept)
    for name in kept_projects | {f.split(":")[0] for f in failed}:
        for log in ("configure.log", "build.log", "ctest.log"):
            if os.path.isfile(os.path.join(args.out, name, log)):
                shutil.copy2(os.path.join(args.out, name, log), os.path.join(kept, f"{name}-{log}"))
print("\nslowest tests:")
for r in sorted(records, key=lambda r: -r["seconds"])[:8]:
    print(f"  {r['seconds']:6.1f} s  {r['project']}:{r['test']}  (beside {len(r['beside'])})")
if report:
    print("\nfailed, or far slower than usual (slow.txt):")
    for line in report:
        print("  " + line)
print(f"\n{len(records)} tests timed: {os.path.join(args.out, 'timings.csv')}")
if kept:
    print(f"this run's logs kept in {kept}")

print(f"\n{passed} projects passed, {len(refused)} refuse this host, "
      f"{len(failed)} failures, {time.time() - t0:.0f} s")
for r in refused:
    print("  refuses:", r)
for f in failed:
    print("  FAIL:", f)
sys.exit(1 if failed else 0)
