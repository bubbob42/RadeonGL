/*
 * vaprule.h -- the card's two rules for a vertex program's draws, over a
 * command stream (test_fboprog.c, test_fbolist.c; test_vprog.c's Unflushed
 * is the first of them).
 *
 * 1. Behind a program's draw SE_VAP_CNTL is written after
 *    SE_TCL_STATE_FLUSH only. MEASURED 2026-12-24 (GLBench
 *    shader.vp.held.program, Hamiller): a glClear right after a draw of a
 *    64-instruction program stopped the CP in 17 runs of 17 without it. A
 *    WAIT_UNTIL in between does not count: nobody has shown that it is enough.
 * 2. all_prog, a program on from the first draw to the last: no draw goes
 *    out without its bit in SE_VAP_CNTL -- the fixed function's state ahead
 *    of a program's draw stopped the card as well (core31.c Core31_Prep).
 *
 * The answer is how often they are broken.
 */
#ifndef VAPRULE_H
#define VAPRULE_H

#include "r2cs.h"
#include "r200reg.h"
#include "r2pvs.h"

static ULONG VapRule(const ULONG *stream, ULONG n, ULONG swap, ULONG all_prog)
{
    ULONG at, h, reg, cnt, k, v, prog, drawn, bad;

    prog = drawn = bad = 0;
    for (at = 0; at < n; )
    {
        h = swap ? R2Cs_Swap32(stream[at]) : stream[at];
        if ((h >> 30) == 0)
        {
            reg = (h & 0x7fffUL) << 2;
            cnt = ((h >> 16) & 0x3fffUL) + 1;
            for (k = 0; k < cnt && (h & 0x8000UL) == 0; k++)
            {
                v = swap ? R2Cs_Swap32(stream[at + 1 + k]) : stream[at + 1 + k];
                if (reg + 4 * k == R_SE_TCL_STATE_FLUSH)
                    drawn = 0;
                else if (reg + 4 * k == R_SE_VAP_CNTL)
                {
                    bad += prog && drawn;
                    prog = (v & R2PVS_VAP_PROG_VTX_SHADER_ENABLE) != 0;
                    drawn = 0;
                }
            }
            at += 1 + cnt;
        }
        else if ((h >> 30) == 3)
        {
            drawn = 1;                  /* a draw, or its arrays */
            bad += all_prog && !prog;
            at += 2 + ((h >> 16) & 0x3fffUL);
        }
        else
            at++;
    }
    return bad;
}

#endif
