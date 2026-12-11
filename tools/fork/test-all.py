"""Build and run every test the toolkit has: each standalone CMake project
under tests/ (and tools/nv2a_replay) on its own, then pytest tools/.

    python tools/fork/test-all.py [-j N] [--out DIR] [--vulkan DIR] [--imgui DIR] [project ...]

Run it before pushing integration (FORK.md, "Working rules"): the root
build covers two of these projects, so a link break in the others (a stub
a test lacks) goes unseen until someone builds that test by hand.

Needs cmake, ctest and a C compiler on PATH (on Windows, a developer
prompt); Ninja when it is on PATH. Each project builds in
<out>/<name>, below-normal priority. Projects that refuse this host on
purpose (POSIX-only, a mingw objdump) are listed and not counted.
Exit status 1 when anything else fails to configure, build or pass.
"""
import argparse
import concurrent.futures
import glob
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# A project's own FATAL_ERROR with one of these means "not on this host".
REFUSALS = ("POSIX", "needs an objdump")
# Per-project options: the d3d8 consumer's default mode is POSIX-only.
EXTRA = {"cmake_d3d8_consumer": ["-DXBOXRECOMP_D3D8_TEST_MODE=EXTERNAL"] if os.name == "nt" else []}
# Built inside the toolkit's own build (src/d3d adds it), not on its own.
NOT_STANDALONE = {"d3d8_smoke"}
# Tests that judge the kernel by how fast threads wake: built with the
# rest, run one at a time once everything else is done.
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
# took ~28 s cold and 0.7 s warm, and beside the other builds cold ones
# passed ctest's 60 s limit.
WARM = {"nv2a_vk"}
# Tests at once, where fewer than every core is faster. nv2a_vk, cache
# warm, alone: at 16 shader-compile.test_combiners took 25-43 s (0.4 s
# alone) and the whole ctest 47 s; at 4, 1.2 s and 33 s.
TEST_JOBS = {"nv2a_vk": 4}

ap = argparse.ArgumentParser()
ap.add_argument("projects", nargs="*")
ap.add_argument("--out", default=os.path.join(ROOT, "build", "tests"))
ap.add_argument("--vulkan", default=os.path.join(ROOT, "..", "deps", "vulkan", "include"),
                help="Vulkan headers, for the renderer's tests and the replay")
ap.add_argument("--imgui", default=os.path.join(ROOT, "..", "deps", "imgui"),
                help="Dear ImGui, for the menu and panel code paths")
ap.add_argument("--no-pytest", action="store_true")
ap.add_argument("-j", "--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2),
                help="projects at once (default: half the cores)")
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
    try:
        tests = json.loads(subprocess.run(
            ["ctest", "--test-dir", os.path.join(b, "build"), "-C", "Release", "--show-only=json-v1"],
            cwd=ROOT, capture_output=True, text=True).stdout)["tests"]
    except (ValueError, KeyError):
        tests = []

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
        codes = list(pool.map(go, [t for t in tests if t.get("command")]))
    spent[log] = time.time() - t
    with open(log, "w") as f:
        f.write(f"{len(codes)} tests run once, untimed, in {spent[log]:.1f} s; "
                f"{sum(c != 0 for c in codes)} did not exit 0 (not counted)\n")


def one(p):
    """Configure, build and test one project: (name, passed, refusal, failures).
    A TIMED project is only built here; its ctest runs at the end."""
    name = os.path.basename(p)
    b = os.path.join(args.out, name)
    os.makedirs(b, exist_ok=True)
    log = os.path.join(b, "configure.log")
    if run(["cmake", "-S", p, "-B", os.path.join(b, "build")] + gen + opts + EXTRA.get(name, []), log) != 0:
        why = refusal(log)
        return name, False, why, [] if why else [f"{name}: configure: {first(log, ('Error', 'error'))}"]
    fails = []
    log = os.path.join(b, "build.log")
    build = ["cmake", "--build", os.path.join(b, "build"), "--config", "Release"]
    if gen:
        build += ["--", "-k", "0", "-j", str(per_job)]
    if run(build, log) != 0:
        fails.append(f"{name}: build: {first(log, ('error', 'Error'))}")
    width = TEST_JOBS.get(name, os.cpu_count() or 2)
    if name in WARM and not fails:
        warm(name, width)
    if name not in TIMED:
        fails += ctest(name, width)
    return name, not fails, "", fails


def pytest():
    log = os.path.join(args.out, "pytest.log")
    # On every core with pytest-xdist (pip install pytest-xdist); one at a time without.
    side = ["-n", "auto"] if importlib.util.find_spec("xdist") else []
    if run([sys.executable, "-m", "pytest", os.path.join(ROOT, "tools"), "-q", "-p", "no:cacheprovider"]
           + side, log) != 0:
        return "pytest", False, "", [f"pytest: {first(log, (' failed',))} (see {log})"]
    return "pytest", True, "", []


# Projects run side by side: a configure uses one core, so one at a time
# leaves most of the machine idle. Each build gets its share of the cores.
jobs = max(1, args.jobs)
per_job = max(2, (os.cpu_count() or 2) // jobs)
failed, refused, passed = [], [], 0
t0 = time.time()
with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
    # The longest first: nv2a_vk's tests are many, each in a process of its own.
    work = [pool.submit(one, p) for p in sorted(projects, key=lambda p: not p.endswith("nv2a_vk"))]
    if not args.no_pytest:
        work.insert(0, pool.submit(pytest))
    built = []
    for f in concurrent.futures.as_completed(work):
        name, ok, why, fails = f.result()
        if why:
            refused.append(f"{name}: {why}")
        failed += fails
        if ok and name in TIMED:
            built.append(name)
            continue
        passed += ok and name != "pytest"
        print(f"{name}: {'refuses' if why else 'ok' if ok else 'FAIL'}", flush=True)

# The timed tests alone, one test at a time, on an otherwise quiet machine.
for name in sorted(built):
    fails = ctest(name, 1)
    failed += fails
    passed += not fails
    print(f"{name} (alone): {'ok' if not fails else 'FAIL'}", flush=True)

# Where the time went: the slowest steps, so the next speed-up is measured.
steps = sorted(spent.items(), key=lambda kv: -kv[1])
with open(os.path.join(args.out, "times.txt"), "w") as f:
    for log, t in steps:
        f.write(f"{t:7.1f} s  {os.path.relpath(log, args.out)}\n")
for kind in ("configure", "build", "warm", "ctest", "pytest"):
    print(f"{kind}: {sum(t for log, t in steps if kind in os.path.basename(log)):.0f} s in all")

print(f"\n{passed} projects passed, {len(refused)} refuse this host, "
      f"{len(failed)} failures, {time.time() - t0:.0f} s")
for r in refused:
    print("  refuses:", r)
for f in failed:
    print("  FAIL:", f)
sys.exit(1 if failed else 0)
