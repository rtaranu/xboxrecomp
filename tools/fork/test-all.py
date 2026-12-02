"""Build and run every test the toolkit has: each standalone CMake project
under tests/ (and tools/nv2a_replay) on its own, then pytest tools/.

    python tools/fork/test-all.py [--out DIR] [--vulkan DIR] [--imgui DIR] [project ...]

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
import glob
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

ap = argparse.ArgumentParser()
ap.add_argument("projects", nargs="*")
ap.add_argument("--out", default=os.path.join(ROOT, "build", "tests"))
ap.add_argument("--vulkan", default=os.path.join(ROOT, "..", "deps", "vulkan", "include"),
                help="Vulkan headers, for the renderer's tests and the replay")
ap.add_argument("--imgui", default=os.path.join(ROOT, "..", "deps", "imgui"),
                help="Dear ImGui, for the menu and panel code paths")
ap.add_argument("--no-pytest", action="store_true")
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


def run(cmd, log):
    with open(log, "w", encoding="utf-8", errors="replace") as f:
        try:
            return subprocess.run(cmd, cwd=ROOT, stdout=f, stderr=subprocess.STDOUT,
                                  creationflags=LOW, timeout=1800).returncode
        except subprocess.TimeoutExpired:
            return "timeout"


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


failed, refused, passed = [], [], 0
t0 = time.time()
for p in projects:
    name = os.path.basename(p)
    b = os.path.join(args.out, name)
    os.makedirs(b, exist_ok=True)
    log = os.path.join(b, "configure.log")
    if run(["cmake", "-S", p, "-B", os.path.join(b, "build")] + gen + opts + EXTRA.get(name, []), log) != 0:
        why = refusal(log)
        if why:
            refused.append(f"{name}: {why}")
        else:
            failed.append(f"{name}: configure: {first(log, ('Error', 'error'))}")
        continue
    log = os.path.join(b, "build.log")
    build = ["cmake", "--build", os.path.join(b, "build"), "--config", "Release"]
    if gen:
        build += ["--", "-k", "0"]
    if run(build, log) != 0:
        failed.append(f"{name}: build: {first(log, ('error', 'Error'))}")
    log = os.path.join(b, "ctest.log")
    if run(["ctest", "--test-dir", os.path.join(b, "build"), "-C", "Release",
            "--output-on-failure", "--timeout", "300"], log) != 0:
        failed.append(f"{name}: ctest: {first(log, ('tests passed',))} (see {log})")
    elif not any(f.startswith(name + ":") for f in failed):
        passed += 1
    print(f"{name}: {'FAIL' if any(f.startswith(name + ':') for f in failed) else 'ok'}", flush=True)

if not args.no_pytest:
    log = os.path.join(args.out, "pytest.log")
    if run([sys.executable, "-m", "pytest", os.path.join(ROOT, "tools"), "-q", "-p", "no:cacheprovider"], log) != 0:
        failed.append(f"pytest: {first(log, (' failed',))} (see {log})")

print(f"\n{passed} projects passed, {len(refused)} refuse this host, "
      f"{len(failed)} failures, {time.time() - t0:.0f} s")
for r in refused:
    print("  refuses:", r)
for f in failed:
    print("  FAIL:", f)
sys.exit(1 if failed else 0)
