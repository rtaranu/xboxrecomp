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
"""
import argparse
import concurrent.futures
import contextlib
import glob
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import threading
import time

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
# Tests that compile Vulkan pipelines: each is run once with no time limit
# before its ctest, to fill the driver's shader cache (NVIDIA: GLCache, per
# exe). A rebuilt test exe or changed SPIR-V starts it cold: test_combiners
# took ~28 s cold and 0.7 s warm.
WARM = {"nv2a_vk"}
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
            return ln.strip()[:160]
    return ""


def tests_of(name):
    b = os.path.join(args.out, name, "build")
    try:
        return json.loads(subprocess.run(
            ["ctest", "--test-dir", b, "-C", "Release", "--show-only=json-v1"],
            cwd=ROOT, capture_output=True, text=True).stdout)["tests"]
    except (ValueError, KeyError):
        return []


def ctest(name, jobs):
    b = os.path.join(args.out, name)
    log = os.path.join(b, "ctest.log")
    if run(["ctest", "--test-dir", os.path.join(b, "build"), "-C", "Release",
            "--output-on-failure", "--timeout", "60", "-j", str(jobs)], log) != 0:
        return [f"{name}: ctest: {first(log, ('tests passed',))} (see {log})"]
    return []


def warm(name, jobs):
    """Each of a project's tests once, untimed, its result ignored: only
    what the driver caches matters."""
    b = os.path.join(args.out, name)
    log = os.path.join(b, "warm.log")
    t = time.time()

    def go(test):
        props = {p["name"]: p["value"] for p in test.get("properties", [])}
        env = dict(os.environ, **dict(e.split("=", 1) for e in props.get("ENVIRONMENT", [])))
        try:
            return subprocess.run(test["command"], cwd=props.get("WORKING_DIRECTORY", ROOT), env=env,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                  creationflags=LOW, timeout=600).returncode
        except subprocess.TimeoutExpired:
            return "timeout"

    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        codes = list(pool.map(go, [t for t in tests_of(name) if t.get("command")]))
    spent[log] = time.time() - t
    with open(log, "w") as f:
        f.write(f"{len(codes)} tests run once, untimed, in {spent[log]:.1f} s; "
                f"{sum(c != 0 for c in codes)} did not exit 0 (not counted)\n")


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


def test(name, width):
    """A built project's tests, holding `width` slots."""
    with slots.take(width) as n:
        if name in WARM:
            warm(name, n)
        return name, ctest(name, n)


def pytest():
    log = os.path.join(args.out, "pytest.log")
    # Workers with pytest-xdist (pip install pytest-xdist); one at a time without.
    xdist = importlib.util.find_spec("xdist") is not None
    with slots.take(PYTEST_WORKERS if xdist else 1) as n:
        side = ["-n", str(n)] if xdist else []
        if run([sys.executable, "-m", "pytest", os.path.join(ROOT, "tools"), "-q", "-p", "no:cacheprovider"]
               + side, log) != 0:
            return "pytest", [f"pytest: {first(log, (' failed',))} (see {log})"]
    return "pytest", []


# Building: a configure uses one core, so one project at a time leaves most
# of the machine idle. Each build gets its share of the cores.
jobs = max(1, args.jobs)
per_job = max(2, (os.cpu_count() or 2) // jobs)
failed, refused, built = [], [], []
t0 = time.time()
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
    fails = ctest(name, 1)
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

print(f"\n{passed} projects passed, {len(refused)} refuse this host, "
      f"{len(failed)} failures, {time.time() - t0:.0f} s")
for r in refused:
    print("  refuses:", r)
for f in failed:
    print("  FAIL:", f)
sys.exit(1 if failed else 0)
