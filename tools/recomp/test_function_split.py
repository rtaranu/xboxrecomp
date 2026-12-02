"""--split-functions: a split function computes exactly what the whole one did."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

import pytest

from . import config
from .c_fixture import compiler, command
from .function_split import split_function
from .translator import FunctionTranslator

# Loops, a back edge across a cut, a switch whose arms jump to other chunks,
# a mid-function return, locals carried both ways, &_cf as a call argument,
# a goto named only in a comment.
LOOPS = """/**
 * sub_00001000
 */
void sub_00001000(void)
{
    uint32_t ebp = 0;
    int _cf = 0; /* carry flag */
    uint32_t _fa = 0, _fb = 0;
    ebp = g_ebp;

loc_00001000: ;
    eax = 0;
    _cf = 1;
loc_00001002: ;
    if (++steps > 10000) return;
    eax += ecx;
    ebp += 1;
    _fa = eax; _fb = ecx;
    if (eax & 1) goto loc_00001010;
    ecx -= 1;
    if (ecx) goto loc_00001002;
    goto loc_00001020;
loc_00001010: ;
    switch (ecx & 3) {
    case 0: ecx -= 1; goto loc_00001002;
    case 1: goto loc_00001020;
    default: break;
    }
    eax ^= (uint32_t)_cf + _fa;
    if (ecx > 100) return;
    ecx -= 1;
    (void)0; /* goto loc_00001099 - dead code, label not in function */
    if (ecx) goto loc_00001002;
loc_00001020: ;
    edx = ebp + (uint32_t)rot(&_cf) + _fb;
    _cf ^= 1;
    if (_cf && edx) eax += edx;
loc_00001030: ;
    eax = eax * 3u + 1u;
    ecx = ecx & 0xffu;
    edx ^= eax;
}
"""

# One basic block: cuts fall between statements, at synthetic labels.
STRAIGHT = """/**
 * sub_00002000
 */
void sub_00002000(void)
{
    uint32_t ebp = 0;
    ebp = g_ebp;

loc_00002000: ;
""" + "".join(
    f"    eax = eax * {k + 3}u + ecx;\n"
    f"    {{ uint32_t _t = eax ^ ebp; ecx += _t >> {k % 7}; }}\n"
    f"    ebp += eax;\n" for k in range(30)) + """    edx = ebp;
}
"""

# The lifter's direction-flag string ops: `if (...) { }` and `else { }` on two
# top-level lines, one statement that no cut may separate.
DF = """/**
 * sub_00004000
 */
void sub_00004000(void)
{
    uint32_t ebp = 0;
    ebp = g_ebp;

loc_00004000: ;
""" + "".join(
    f"    eax = eax * {k + 3}u + ecx;\n"
    f"    if (!g_df) {{ edx += eax; ecx += {k}u; }}\n"
    f"    else {{ edx -= eax; ecx -= {k}u; }}\n" for k in range(20)) + """    ebp += edx;
    edx ^= ebp;
}
"""


def _entry_variant(code, label):
    """What entry_stub makes of a function: renamed, entered at a label."""
    code = code.replace("void sub_00001000(void)", "void sub_00001008(void)")
    first = code.find("\nloc_")
    return (code[:first] + f"\n    /* entered at */\n    goto {label};\n"
            + code[first:])


def test_small_function_untouched():
    code, how = split_function(LOOPS, 1000)
    assert how == "small" and code == LOOPS


def test_split_structure():
    code, how = split_function(LOOPS, 12)
    kind, chunks, cross = how.split(":")
    assert kind == "split" and int(chunks) >= 3, how
    assert "struct sub_00001000_st { uint32_t next; uint32_t ebp; int _cf; " \
           "uint32_t _fa; uint32_t _fb; };" in code
    assert re.search(r"static RECOMP_NOINLINE void sub_00001000_c0\(", code)
    assert f" * Split into {chunks} chunks" in code
    # The comment is not a jump and is left as it was.
    assert "(void)0; /* goto loc_00001099 - dead code" in code
    # The whole function's code survives, rewritten only at jumps.
    assert code.count("eax = eax * 3u + 1u;") == 1


@pytest.mark.parametrize("reason,line", [
    ("setjmp", "    if (setjmp(g_jb)) { return; }"),
    ("C++ EH arm in a block",
     "    if (eax) {\n    if (setjmp(*recomp_cxx_eh_arm(esp))) { return; }\n    }"),
    ("address of _cf", "    g_ptr = (uintptr_t)&_cf;"),
    ("declaration in body", "    uint32_t _late = eax;"),
])
def test_left_whole(reason, line):
    code = LOOPS.replace("    eax = eax * 3u + 1u;\n",
                         line + "\n    eax = eax * 3u + 1u;\n")
    out, how = split_function(code, 12)
    assert how == f"whole:{reason}" and out == code


def test_straight_line_cut_between_statements():
    code, how = split_function(STRAIGHT, 30)
    assert how.startswith("split:"), how
    assert "sub_00002000_split1: ;" in code
    # Never inside the braces of a block-scoped temporary.
    for chunk in re.split(r"(?m)^static RECOMP_NOINLINE void sub_00002000_c\d+\(struct sub_00002000_st \*_s\)$",
                          code)[1:]:
        body = chunk.split("\n}\n")[0]           # without the closing brace
        assert body.count("{") - 1 == body.count("}"), body


def test_no_cut_before_else():
    for n in range(4, 61):
        code, how = split_function(DF, n)
        assert how.startswith("split:"), (n, how)
        assert not re.search(r"(?m)^\w+: ;\n\s*else\b", code), (n, code)


def test_tiny_thresholds_finish():
    # Chunks of one line: each cut must still move past the one before it.
    # In a child process, so a regression fails instead of hanging.
    src = ("from tools.recomp.function_split import split_function\n"
           "from tools.recomp.test_function_split import LOOPS\n"
           "print([split_function(LOOPS, n)[1].split(':')[0] for n in (1, 2, 3)])\n")
    r = subprocess.run([sys.executable, "-c", src], capture_output=True, text=True,
                       cwd=Path(__file__).resolve().parents[2], timeout=30)
    assert r.stdout.strip() == "['split', 'split', 'split']", r.stdout + r.stderr


def test_cuts_avoid_loops():
    # The loop at loc_00001002 runs to loc_00001020's back edges; a cut that
    # no back edge spans exists past it, at loc_00001020 or later.
    code, _ = split_function(LOOPS, 40)
    cuts = re.findall(r"case 0x(\d)0000u: goto (\w+);", code)
    firsts = [lab for k, lab in cuts]
    assert "loc_00001002" not in firsts[1:] and "loc_00001010" not in firsts[1:], code


HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#define RECOMP_NOINLINE
static uint32_t eax, ecx, edx, g_ebp, g_df, steps;
static uintptr_t g_ptr;
static int rot(int *cf) { int v = *cf; *cf = !v; return v; }
"""


def _compare(cases):
    """cases: {tag: (whole code, split code, function name)}; runs both forms
    over the same inputs and compares the register results."""
    cc = compiler()
    if not cc:
        pytest.skip("C compiler unavailable")
    out = {}
    for form in (0, 1):
        src = HARNESS
        main = "int main(void) {"
        for tag, (whole, split, name) in cases.items():
            src += (whole, split)[form]
            main += f"""
    for (uint32_t i = 1; i < 60; i++) {{
        eax = 7; ecx = i; edx = 0; g_ebp = i * 5; g_df = i & 1; steps = 0;
        {name}();
        printf("{tag} %u %08x %08x %08x %u\\n", (unsigned)i,
               (unsigned)eax, (unsigned)ecx, (unsigned)edx, (unsigned)steps);
    }}"""
        src += main + "\n    return 0;\n}\n"
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "t.c"
            source.write_text(src)
            exe = Path(temp) / "t.exe"
            r = subprocess.run(command(cc, [source], exe), capture_output=True,
                               text=True)
            assert r.returncode == 0, r.stdout + r.stderr + src
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            assert r.returncode == 0, r.stderr
            out[form] = r.stdout
    assert out[0] == out[1]
    assert out[0].count("\n") == 59 * len(cases)


def test_split_runs_the_same():
    cases = {}
    for n in (12, 20, 40):
        code, how = split_function(LOOPS, n)
        assert how.startswith("split:"), how
        tag = f"loops{n}"
        rename = lambda c: c.replace("sub_00001000", f"sub_{tag}")
        cases[tag] = (rename(LOOPS), rename(code), f"sub_{tag}")
    for n in (30, 60):
        code, how = split_function(STRAIGHT, n)
        assert how.startswith("split:"), how
        tag = f"straight{n}"
        rename = lambda c: c.replace("sub_00002000", f"sub_{tag}")
        cases[tag] = (rename(STRAIGHT), rename(code), f"sub_{tag}")
    for n in (8, 20):
        code, how = split_function(DF, n)
        assert how.startswith("split:"), how
        tag = f"df{n}"
        rename = lambda c: c.replace("sub_00004000", f"sub_{tag}")
        cases[tag] = (rename(DF), rename(code), f"sub_{tag}")
    # Entry variants: entered mid-function, in a chunk other than the first.
    for label in ("loc_00001010", "loc_00001020", "loc_00001030"):
        whole = _entry_variant(LOOPS, label)
        code, how = split_function(whole, 12)
        assert how.startswith("split:"), how
        tag = f"entry{label[-4:]}"
        rename = lambda c: c.replace("sub_00001008", f"sub_{tag}")
        cases[tag] = (rename(whole), rename(code), f"sub_{tag}")
    _compare(cases)


# A C++ EH function as the translator writes it: two arms; a throw resumes
# at a catch continuation, at a tail continuation, or is lost.
_EH_ARM = ("    if (setjmp(*recomp_cxx_eh_arm(esp))) {{ ebp = g_seh_ebp; "
           "if (g_cxx_eh_resume == 0x00003040u) goto loc_00003040; "
           "if (g_cxx_eh_resume == 0x00003050u) {{ g_seh_ebp = ebp; tail(); return; }} "
           "recomp_cxx_eh_lost(0x0000{n}u, g_cxx_eh_resume); return; }} "
           "/* C++ EH frame: catch resumes here */\n")
EH = """/**
 * sub_00003000
 */
void sub_00003000(void)
{
    uint32_t ebp = 0;
    int _cf = 0;
    ebp = g_ebp;

loc_00003000: ;
    esp -= 16;
    ebp = esp;
    g_seh_ebp = ebp + 3;
    fs0 = esp;
""" + _EH_ARM.format(n="3000") + "".join(
    f"    eax = eax * {k + 3}u + ecx; maybe_throw();\n"
    f"    ebp += eax & 0xffu; _cf = (int)(eax & 1);\n" for k in range(12)) + """\
    fs0 = esp + 4;
""" + _EH_ARM.format(n="3001") + "".join(
    f"    ecx = ecx * {k + 5}u ^ eax; maybe_throw();\n"
    f"    ebp ^= ecx; edx += (uint32_t)_cf;\n" for k in range(12)) + """\
    edx += ebp;
    return;
loc_00003040: ;
    edx = ebp * 7u + eax;
    eax ^= ecx;
}
"""

EH_HARNESS = r"""
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#define RECOMP_NOINLINE
static uint32_t eax, ecx, edx, esp, fs0, g_ebp, g_seh_ebp, g_cxx_eh_resume;
static uint32_t steps, throw_at, resume, lost;
static jmp_buf g_jb[2];
static jmp_buf *recomp_cxx_eh_arm(uint32_t node) { return &g_jb[node & 1]; }
static void recomp_cxx_eh_lost(uint32_t f, uint32_t r) { lost += f ^ r; }
static void tail(void) { edx ^= 0x5a5a5a5au + g_seh_ebp; }
static void maybe_throw(void)
{
    if (++steps == throw_at) {
        g_cxx_eh_resume = resume;
        g_seh_ebp += 0x100u;
        longjmp(g_jb[fs0 & 1], 1);
    }
}
"""


def test_cxx_eh_split_runs_the_same():
    cc = compiler()
    if not cc:
        pytest.skip("C compiler unavailable")
    code, how = split_function(EH, 16)
    assert how.startswith("split:") and int(how.split(":")[1]) >= 3, how
    # Only the dispatcher calls setjmp, once per arm.
    assert code.count("setjmp(") == 2, code
    for c in re.split(r"(?m)^static RECOMP_NOINLINE void sub_00003000_c\d+"
                      r"\(struct sub_00003000_st \*_s\)$", code)[1:]:
        assert "setjmp" not in c.split("\n}\n")[0]
    out = {}
    for form, src in enumerate((EH, code)):
        main = """int main(void) {
    for (uint32_t i = 0; i < 81; i++) {
        eax = 7; ecx = i; edx = 0; esp = 0x1000; g_ebp = 0; g_seh_ebp = 0;
        g_cxx_eh_resume = 0; steps = 0; lost = 0; throw_at = i / 3;
        resume = (uint32_t[]){0x3040u, 0x3050u, 0x3060u}[i % 3];
        sub_00003000();
        printf("%u %08x %08x %08x %08x %u\\n", (unsigned)i, (unsigned)eax,
               (unsigned)ecx, (unsigned)edx, (unsigned)lost, (unsigned)steps);
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "t.c"
            source.write_text(EH_HARNESS + src + main)
            exe = Path(temp) / "t.exe"
            r = subprocess.run(command(cc, [source], exe), capture_output=True,
                               text=True)
            assert r.returncode == 0, r.stdout + r.stderr
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            assert r.returncode == 0, r.stderr
            out[form] = r.stdout
    assert out[0] == out[1]
    assert out[0].count("\n") == 81


def test_translator_option():
    # mov eax,1; then 40 x (add eax,ecx; jnz +0); ret -- many labels.
    image = bytes.fromhex("b801000000" + "01c87500" * 40 + "c3")
    base = 0x10000
    config._install([config.Section(".text", base, len(image), 0, len(image), True)],
                    entry_point=base, kernel_thunk_addr=base, origin="function-split")
    db = {base: {"start": hex(base), "end": base + len(image), "_addr": base,
                 "size": len(image)}}
    t = FunctionTranslator(image, db)
    whole = t.translate_function(base, db[base])
    assert "_st" not in whole
    t.split_lines = 60
    split = t.translate_function(base, db[base])
    assert "struct sub_00010000_st" in split, split
    assert t.split_report["split"] == 1 and t.split_report["chunks"] >= 2
