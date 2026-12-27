/*
 * fogrule.h -- the card's rule for the fog, over a command stream
 * (test_fog.c, test_fbolist.c).
 *
 * MEASURED 2026-12-27 (GLFogSw, Hamiller; the numbers: src/core/fogfinal.c):
 * PP_CNTL's FOG_ENABLE or PP_FOG_COLOR changed by itself is lost now and then,
 * with one other register of the three as well; PP_MISC, PP_FOG_COLOR and
 * PP_CNTL in this order, nothing between them, never was, for the switch and
 * for the colour, a PP_CNTL ahead of them or not.
 * So no draw may have another fog than the draw before it without the three
 * in between, with what the registers hold at the draw. A PP_CNTL behind them
 * with the same fog bit is let through (a fragment shader's image), and so is
 * the bit alone behind WAIT_UNTIL 3D_IDLE, never lost either (a present's).
 *
 * The answer is how many draws break it. The state goes from one stream to
 * the next; all zero is a card without fog.
 */
#ifndef FOGRULE_H
#define FOGRULE_H

#include "r2cs.h"
#include "r200reg.h"

#define FOGRULE_ENABLE 0x00400000UL     /* PP_CNTL */

struct FogRuleState
{
    ULONG on, color;                    /* the last draw's */
    ULONG cntl, reg_color;              /* the registers */
    ULONG have, g_on, g_color;          /* a group since the last draw */
    ULONG idle, c_idle;                 /* a wait since the last draw; PP_CNTL behind it */
    ULONG changes;                      /* draws with another fog than the one before */
    ULONG groups;
    ULONG ones;                         /* 0xffffffff written to PP_CNTL */
};

static ULONG FogRule(struct FogRuleState *s, const ULONG *stream, ULONG n, ULONG swap)
{
    ULONG at, h, reg, cnt, k, v, bad, lead, on, op;

    bad = lead = 0;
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
                if (reg + 4 * k == R_WAIT_UNTIL && (v & R_WAIT_3D_IDLECLEAN))
                    s->idle = 1;
                else if (reg + 4 * k == R_PP_FOG_COLOR)
                    s->reg_color = v;
                else if (reg + 4 * k == R_PP_CNTL)
                {
                    s->cntl = v;
                    s->c_idle = s->idle;
                    s->ones += v == 0xffffffffUL;
                    if (lead)
                    {
                        s->groups++;
                        s->have = 1;
                        s->g_on = (v & FOGRULE_ENABLE) != 0;
                        s->g_color = s->reg_color;
                    }
                }
            }
            lead = reg == R_PP_MISC && cnt == 2;
            at += 1 + cnt;
        }
        else if ((h >> 30) == 3)
        {
            op = (h >> 8) & 0xff;
            if (op >= 0x34 && op <= 0x36)       /* 3D_DRAW_VBUF_2, _IMMD_2, _INDX_2 */
            {
                on = (s->cntl & FOGRULE_ENABLE) != 0;
                if (on != s->on || (on && s->reg_color != s->color))
                {
                    s->changes++;
                    bad += !(s->have && s->g_on == on && (!on || s->g_color == s->reg_color))
                        && !(on != s->on && s->c_idle && (!on || s->reg_color == s->color));
                }
                s->on = on;
                s->color = s->reg_color;
                s->have = s->idle = s->c_idle = 0;
            }
            lead = 0;
            at += 2 + ((h >> 16) & 0x3fffUL);
        }
        else
        {
            lead = 0;
            at++;
        }
    }
    return bad;
}

#endif
