#!/usr/bin/env python3
"""Compare kernel_threads runs case by case.

    compare.py console=<file> one=<file>

Each file is the title's results.txt or a run's log (stderr, where the
runtime writes the title's DbgPrint lines): any line "<case> <kind> <payload>"
with a known kind is read, everything else is skipped. Any labels work; the
one named "console" is the reference.

  invariant  the title decided: the payload starts with ok or FAIL
  exact      must equal the console's payload
  measured   "<name>=<ticks> ..." pairs, each within --range of the console's

A case missing from a run (a hang, a crash, a run ended early) is reported
as missing.
"""
import argparse
import sys

KINDS = ("invariant", "exact", "measured")


def read_run(path):
    cases = {}
    order = []
    with open(path, "rb") as f:
        for raw in f:
            line = raw.decode("utf-8", "replace").strip()
            parts = line.split(" ", 2)
            if len(parts) < 2 or parts[1] not in KINDS:
                continue
            name, kind = parts[0], parts[1]
            payload = parts[2] if len(parts) > 2 else ""
            if name not in cases:
                order.append(name)
            cases[name] = (kind, payload)
    return cases, order


def numbers(payload):
    out = {}
    for tok in payload.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            try:
                out[k] = int(v, 0)
            except ValueError:
                pass
    return out


def judge(kind, payload, ref, rng):
    if payload is None:
        return "missing"
    if kind == "invariant":
        return "ok" if payload.startswith("ok") else "FAIL"
    if ref is None:
        return "no console reference yet"
    if kind == "exact":
        return "same" if payload == ref else "differs"
    have, want = numbers(payload), numbers(ref)
    for k, w in want.items():
        h = have.get(k)
        if h is None or abs(h - w) > max(1, abs(w) * rng):
            return "out of range"
    return "in range"


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("runs", nargs="+", help="label=file")
    ap.add_argument("--range", type=float, default=0.25,
                    help="measured: allowed fraction off the console (0.25)")
    ap.add_argument("--payloads", action="store_true",
                    help="print each run's payload under the verdicts")
    args = ap.parse_args()

    runs = []
    for spec in args.runs:
        label, _, path = spec.partition("=")
        if not path:
            sys.exit(f"expected label=file, got {spec!r}")
        runs.append((label, *read_run(path)))

    console = next((r[1] for r in runs if r[0] == "console"), None)
    names = []
    for _, cases, order in runs:
        for n in order:
            if n not in names:
                names.append(n)

    width = max(len(n) for n in names) if names else 10
    print(f"{'case':<{width}}  " + "  ".join(f"{r[0]:<12}" for r in runs))
    bad = 0
    for n in names:
        kind = next(r[1][n][0] for r in runs if n in r[1])
        ref = console[n][1] if console and n in console else None
        verdicts = []
        for label, cases, _ in runs:
            payload = cases[n][1] if n in cases else None
            v = judge(kind, payload, None if label == "console" else ref,
                      args.range)
            if label == "console" and kind != "invariant" and payload is not None:
                v = "reference"
            if v in ("FAIL", "differs", "out of range", "missing"):
                bad += 1
            verdicts.append(v)
        print(f"{n:<{width}}  " + "  ".join(f"{v:<12}" for v in verdicts)
              + f"  [{kind}]")
        if args.payloads:
            for label, cases, _ in runs:
                if n in cases:
                    print(f"{'':<{width}}    {label}: {cases[n][1]}")
    if console is None:
        print("\nno console run given: exact and measured cases have no reference yet")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
