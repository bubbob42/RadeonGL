#!/usr/bin/env python3
"""check_btst.py -- no bit test on the wrong byte (a GCC 6.5 fault).

BTST, BCHG, BCLR and BSET work on ONE byte in memory and take the bit number
modulo 8. GCC 6.5.0b's rule for a one-bit test on an argument left on the
stack (m68k.md, *tst_bftst_mem) writes the number 7 - P for bit field
position P, which is right for P < 8 only: `if (flags & 0x10)` on a long
argument becomes

    btst #-20,(8,a5)        bit 4 of the FIRST byte: bit 28 of the long
    btst #4,(11,a5)         what it should be

so the condition is false whatever the caller passes. It happens when the
argument is tested once and has no register, and comes and goes with the code
around it.

FOUND 2026-12-27: GLBench's test of a vertex program never enabled it in one
build of two; the released RadeonGL 0.76 had one in lib/rglss.c, Unit().

The way round it in the source: test the value another way there (compare it,
or take the bit from a local that is used again).

Usage: check_btst.py FILE...    objects or linked programs
                                (GCC_OBJDUMP: the objdump to use)
Exit 1 when one is found, naming the function.
"""

import os
import re
import subprocess
import sys

OBJDUMP = os.environ.get("GCC_OBJDUMP", "m68k-amigaos-objdump")

FUNC = re.compile(r"^[0-9a-f]+ <(.*)>:$")
# the opcode 08xx, then the bit number's word: 00E0 to 00FF is -32 to -1
BAD = re.compile(r"^\s*([0-9a-f]+):\s+08[0-9a-f]{2} 00[ef][0-9a-f]\b.*\t"
                 r"((?:btst|bchg|bclr|bset) #-\d+,(?!%?d[0-7]\s*$).+)$")


def scan(path):
    run = subprocess.run([OBJDUMP, "-d", "-m", "m68k:68060", path],
                         capture_output=True, text=True, errors="replace")
    if run.returncode != 0 or "<" not in run.stdout:
        sys.exit("check_btst.py: %s: nothing to read (%s)" % (path, run.stderr.strip()))
    found = []
    fn = "?"
    for line in run.stdout.splitlines():
        m = FUNC.match(line)
        if m:
            fn = m.group(1)
            continue
        m = BAD.match(line)
        if m:
            found.append((fn, m.group(1), m.group(2)))
    return found


def main(argv):
    bad = 0
    for path in argv[1:]:
        for fn, at, text in scan(path):
            print("%s: %s at %s: %s tests the wrong byte (GCC 6.5, see "
                  "tools/check_btst.py)" % (path, fn, at, text))
            bad += 1
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
