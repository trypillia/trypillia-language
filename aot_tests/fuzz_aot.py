#!/usr/bin/env python3
"""Random differential fuzzer: interpreter vs `trypillia build --aot`.

    aot_tests/fuzz_aot.py <trypillia> <libtrypillia_rt.a> [count=100] [seed=1]

Generates random programs in the Phase-1 AOT subset (numbers, booleans, nil,
globals, block locals, if/else, bounded while loops, every unary/binary
operator; mostly well-typed, with a few ill-typed ops that make the VM panic) and
checks that the AOT binary matches the interpreter on stdout, exit code and
the "Panic:" line. Failing programs are kept in ./fuzz-failures/.

Standard library only.
"""
import os
import random
import shlex
import subprocess
import sys
import tempfile

NUMS = ["0", "1", "2", "3", "5", "7", "10", "-1", "-3", "-8", "0.5", "2.5", "-0.25",
        "100", "255", "65535", "2147483647", "2147483648", "4294967296", "-2147483648",
        "31", "32", "33"]
NUM_BIN = ["+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>"]
CMP = ["<", "<=", ">", ">=", "==", "!="]
BAD_RATE = 0.002  # chance to inject an ill-typed operation (exercises Panic paths)


class Gen:
    """Typed generator: scope is a list of (name, 'n'|'b') so most programs are
    well-typed and actually run to completion; a few ill-typed ops are mixed in."""

    def __init__(self, rng):
        self.r = rng
        self.counter = 0

    def bad(self):
        r = self.r
        return r.choice(["(true + 1)", "(nil - 2)", "(1 < nil)", "(-true)", "(true & 1)",
                         "(1 << false)", "(~nil)", "(false * false)", "(nil / 1)", "(true % 2)"])

    def nexpr(self, scope, d):
        r = self.r
        if r.random() < BAD_RATE:
            return self.bad()
        nums = [n for n, t in scope if t == "n"]
        if d <= 0 or r.random() < 0.25:
            if nums and r.random() < 0.5:
                return r.choice(nums)
            return r.choice(NUMS)
        if r.random() < 0.15:
            # The operand is parenthesised: "-" followed by a negative literal would otherwise
            # read "--0.25", the prefix decrement operator.
            return "(%s(%s))" % (r.choice(["-", "~"]), self.nexpr(scope, d - 1))
        return "(%s %s %s)" % (self.nexpr(scope, d - 1), r.choice(NUM_BIN), self.nexpr(scope, d - 1))

    def bexpr(self, scope, d):
        r = self.r
        bools = [n for n, t in scope if t == "b"]
        if d <= 0 or r.random() < 0.2:
            if bools and r.random() < 0.5:
                return r.choice(bools)
            return r.choice(["true", "false"])
        c = r.random()
        if c < 0.40:
            return "(%s %s %s)" % (self.nexpr(scope, d - 1), r.choice(CMP), self.nexpr(scope, d - 1))
        if c < 0.55:
            return "(%s %s %s)" % (self.bexpr(scope, d - 1), r.choice(["==", "!="]), self.bexpr(scope, d - 1))
        if c < 0.65:
            return "(%s %s %s)" % (r.choice(["nil", self.nexpr(scope, 1), self.bexpr(scope, 1)]),
                                    r.choice(["==", "!="]), r.choice(["nil", "0", "false", "true"]))
        if c < 0.75:
            return "(!%s)" % r.choice([self.bexpr(scope, d - 1), self.nexpr(scope, 1), "nil"])
        return "(%s %s %s)" % (self.bexpr(scope, d - 1), r.choice(["&&", "||"]), self.bexpr(scope, d - 1))

    def anyexpr(self, scope, d):
        return self.nexpr(scope, d) if self.r.random() < 0.6 else self.bexpr(scope, d)

    def block(self, scope, depth, n):
        local = list(scope)
        return "\n".join(self.stmt(local, depth) for _ in range(n))

    def stmt(self, scope, depth):
        r = self.r
        c = r.random()
        if c < 0.30 or not scope:
            return "print(%s);" % self.anyexpr(scope, 3)
        if c < 0.50:
            self.counter += 1
            name = "v%d" % self.counter
            if r.random() < 0.65:
                e, t = self.nexpr(scope, 3), "n"
            else:
                e, t = self.bexpr(scope, 3), "b"
            scope.append((name, t))
            return "let %s = %s;" % (name, e)
        if c < 0.66:
            name, t = r.choice(scope)
            e = self.nexpr(scope, 3) if t == "n" else self.bexpr(scope, 3)
            return "%s = %s;" % (name, e)
        if c < 0.84 and depth > 0:
            cond = self.bexpr(scope, 2) if r.random() < 0.85 else self.nexpr(scope, 1)
            return "if (%s) {\n%s\n} else {\n%s\n}" % (
                cond, self.block(scope, depth - 1, 2), self.block(scope, depth - 1, 2))
        if depth > 0:
            self.counter += 1
            i = "i%d" % self.counter
            return "let %s = 0;\nwhile (%s < 3) {\n%s\n%s = %s + 1;\n}" % (
                i, i, self.block(scope, depth - 1, 2), i, i)
        return "print(%s);" % self.anyexpr(scope, 2)

    def program(self):
        scope = []
        lines = []
        for k in range(3):
            name = "g%d" % k
            if k < 2:
                lines.append("let %s = %s;" % (name, self.nexpr(scope, 2)))
                scope.append((name, "n"))
            else:
                lines.append("let %s = %s;" % (name, self.bexpr(scope, 2)))
                scope.append((name, "b"))
        for _ in range(self.r.randint(5, 10)):
            lines.append(self.stmt(scope, 2))
        lines.append("print(%s);" % self.anyexpr(scope, 3))
        return "\n".join(lines) + "\n"


def run(cmd, timeout=20, env=None):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout, env=env)
    return p.returncode, p.stdout, p.stderr.decode("utf-8", "replace")


def panic_line(err):
    for line in err.splitlines():
        if line.startswith("Panic:"):
            return line
    return ""


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    try_bin = os.path.abspath(sys.argv[1])
    rt = os.path.abspath(sys.argv[2])
    count = int(sys.argv[3]) if len(sys.argv) > 3 else 100
    seed = int(sys.argv[4]) if len(sys.argv) > 4 else 1
    env = dict(os.environ, TRYPILLIA_RT_PATH=rt)
    emu = shlex.split(os.environ.get("TRYPILLIA_EMU", ""))
    rng = random.Random(seed)
    gen = Gen(rng)

    work = tempfile.mkdtemp(prefix="aotfuzz-")
    bad = 0
    skipped = 0
    panics = 0
    for n in range(count):
        src = gen.program()
        path = os.path.join(work, "p%d.try" % n)
        binp = os.path.join(work, "p%d.exe" % n if os.name == "nt" else "p%d.bin" % n)
        with open(path, "w") as f:
            f.write(src)
        try:
            erc, eout, eerr = run(emu + [try_bin, path], env=env)
        except subprocess.TimeoutExpired:
            skipped += 1
            continue
        if "Error while parsing" in eerr:
            skipped += 1
            continue
        brc, _, berr = run(emu + [try_bin, "build", "--aot", path, binp], env=env)
        if brc != 0:
            print("[seed %d #%d] build --aot failed:\n%s\n%s" % (seed, n, berr.strip()[-300:], src))
            bad += 1
            continue
        try:
            grc, gout, gerr = run(emu + [binp], env=env)
        except subprocess.TimeoutExpired:
            grc, gout, gerr = -999, b"", "timeout"
        if erc == 1:
            panics += 1
        if (erc, eout, panic_line(eerr)) != (grc, gout, panic_line(gerr)):
            bad += 1
            os.makedirs("fuzz-failures", exist_ok=True)
            keep = os.path.join("fuzz-failures", "seed%d_%d.try" % (seed, n))
            with open(keep, "w") as f:
                f.write(src)
            print("[seed %d #%d] MISMATCH (saved %s)" % (seed, n, keep))
            print("  interp: rc=%s out=%r %s" % (erc, eout[:160], panic_line(eerr)))
            print("  aot   : rc=%s out=%r %s" % (grc, gout[:160], panic_line(gerr)))
    ran = count - skipped
    print("fuzz: %d programs compared (%d skipped), %d of them end in a Panic, %d mismatches" % (
        ran, skipped, panics, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
