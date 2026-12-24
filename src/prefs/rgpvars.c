/*
 * rgpvars.c -- the RadeonGL preferences editor's model: the 21 documented
 * variables, what the window shows for each, and Use / Save.
 *
 * Every value is read the way the library reads it (lib/rgl.c,
 * cardflip.c, cardwait.c, rglss.c: mostly the first character), so the
 * window shows what RadeonGL will do. A value no entry of a cycle names
 * (csbnowait, a helper priority of 5) gets an entry of its own, "<value>
 * (set outside)", and stays as it was unless it is changed.
 *
 * Use writes ENV:, Save ENVARC: and ENV: -- only the settings changed in
 * the window, each as one file (what SetEnv writes). A setting at its
 * default is deleted. On AmigaOS 3.2 ENV: is a link onto ENVARC: (stock
 * Startup-Sequence), and a deleted ENV: file lets ENVARC:'s show through:
 * Save deletes ENVARC:'s first, and Use of a default over a saved value
 * writes the word "default" into ENV: instead (every variable reads it as
 * not set; RadeonGLLog, a path, gets its default path), as it does when a
 * delete showed something through anyway.
 */

#include "rgprefs.h"

/* the table's order: these indices name variables with their own rules (a
 * page lists its rows in this order; V_NOMEM, a row of the Speed page, is
 * last in the table so that rgpgui.c's indices of the others stay) */
#define V_BUFFERS   0
#define V_FLIP      1
#define V_HELPER    2
#define V_DPRIO     3
#define V_SUPER     4
#define V_CHECK     5
#define V_OVERLAP   6
#define V_LOCKED    7
#define V_DIRECT    8
#define V_UCACHE    9
#define V_HEAP      10
#define V_WATCHDOG  11
#define V_PREWAIT   12
#define V_PPWAIT    13
#define V_BLEND     14
#define V_SLEEP     15
#define V_CARD      16
#define V_LOG       17
#define V_SERIAL    18
#define V_MOVE16    19
#define V_NOMEM     20

#define LOG_DEFAULT "PROGDIR:radeongl.log"

#define N0 0, { 0 }
const struct PVar PV_Table[PV_COUNT] =
{
    { "RadeonGLBuffers", PG_DISPLAY, PK_CYCLE, MSG_LBL_BUFFERS,
      3, { MSG_CHO_PROGRAM, MSG_CHO_TWO, MSG_CHO_THREE },
      { "", "2", "3", NULL }, 0, 0, 0, MSG_HELP_BUFFERS },
    { "RadeonGLFlip", PG_DISPLAY, PK_CYCLE, MSG_LBL_FLIP,
      2, { MSG_CHO_PAN, MSG_CHO_CSB },
      { "", "csb", NULL }, 0, 0, 0, MSG_HELP_FLIP },
    { "RadeonGLHelperPri", PG_DISPLAY, PK_CYCLE, MSG_LBL_HELPER,
      4, { MSG_CHO_DEFAULT, MSG_CHO_M1, MSG_CHO_0, MSG_CHO_P1 },
      { "", "-1", "0", "+1", NULL }, 0, 0, 0, MSG_HELP_HELPER },
    { "RadeonGLDisplayPriority", PG_DISPLAY, PK_CYCNUM, MSG_LBL_DPRIO,
      3, { MSG_CHO_DRIVER, MSG_CHO_HIGH, MSG_CHO_POINT },
      { "", "high", NULL }, 0, 127, 0, MSG_HELP_DPRIO },
    { "RadeonGLSupersample", PG_DISPLAY, PK_CYCLE, MSG_LBL_SUPER,
      3, { MSG_CHO_OFF, MSG_CHO_2X2, MSG_CHO_1X2 },
      { "", "2x2", "1x2", NULL }, 0, 0, 0, MSG_HELP_SUPER },

    { "RadeonGLCheck", PG_SPEED, PK_CHECK, MSG_LBL_CHECK, N0,
      { "0", "", NULL }, 0, 0, 0, MSG_HELP_CHECK },
    { "RadeonGLOverlap", PG_SPEED, PK_CHECK, MSG_LBL_OVERLAP, N0,
      { "0", "", NULL }, 0, 0, 0, MSG_HELP_OVERLAP },
    { "RadeonGLLocked", PG_SPEED, PK_CHECK, MSG_LBL_LOCKED, N0,
      { "0", "", NULL }, 0, 0, 0, MSG_HELP_LOCKED },
    { "RadeonGLDirect", PG_SPEED, PK_CHECK, MSG_LBL_DIRECT, N0,
      { "", "1", NULL }, 0, 0, 0, MSG_HELP_DIRECT },
    { "RadeonGLUploadCache", PG_SPEED, PK_CYCNUM, MSG_LBL_UCACHE,
      3, { MSG_CHO_GROWS, MSG_CHO_OFF, MSG_CHO_FIXED },
      { "", "0", NULL }, 1, 256, 8, MSG_HELP_UCACHE },
    { "RadeonGLHeapMax", PG_SPEED, PK_CYCLE, MSG_LBL_HEAP,
      6, { MSG_CHO_DEFAULT, MSG_CHO_8MB, MSG_CHO_12MB, MSG_CHO_16MB, MSG_CHO_24MB, MSG_CHO_32MB },
      { "", "8", "12", "16", "24", "32", NULL }, 0, 0, 0, MSG_HELP_HEAP },

    { "RadeonGLWatchdog", PG_WAITS, PK_NUMBER, MSG_LBL_WATCHDOG, N0,
      { NULL }, 0, 1000, 50, MSG_HELP_WATCHDOG },
    { "RadeonGLPreWait", PG_WAITS, PK_CHECK, MSG_LBL_PREWAIT, N0,
      { "0", "", NULL }, 0, 0, 0, MSG_HELP_PREWAIT },
    { "RadeonGLPpWait", PG_WAITS, PK_CHECK, MSG_LBL_PPWAIT, N0,
      { "0", "", NULL }, 0, 0, 0, MSG_HELP_PPWAIT },
    { "RadeonGLBlendWait", PG_WAITS, PK_CHECK, MSG_LBL_BLEND, N0,
      { "0", "", NULL }, 0, 0, 0, MSG_HELP_BLEND },
    { "RadeonGLWaitSleep", PG_WAITS, PK_NUMBER, MSG_LBL_SLEEP, N0,
      { NULL }, 0, 20000, 500, MSG_HELP_SLEEP },

    { "RadeonGLCard", PG_TESTING, PK_CYCLE, MSG_LBL_CARD,
      3, { MSG_CHO_RADEON_ELSE, MSG_CHO_RADEON_ONLY, MSG_CHO_NULL },
      { "", "Radeon", "Null", NULL }, 0, 0, 0, MSG_HELP_CARD },
    { "RadeonGLLog", PG_TESTING, PK_CYCSTR, MSG_LBL_LOG,
      3, { MSG_CHO_BESIDE, MSG_CHO_NONE, MSG_CHO_FILE },
      { "", "NIL:", NULL }, 0, 0, 0, MSG_HELP_LOG },
    { "RadeonGLSerial", PG_TESTING, PK_CYCLE, MSG_LBL_SERIAL,
      3, { MSG_CHO_OFF, MSG_CHO_RESETS, MSG_CHO_RESETS_DOTS },
      { "", "1", "2", NULL }, 0, 0, 0, MSG_HELP_SERIAL },
    { "RadeonGLMove16", PG_TESTING, PK_CYCLE, MSG_LBL_MOVE16,
      3, { MSG_CHO_OFF, MSG_CHO_BURSTS_FLUSH, MSG_CHO_BURSTS },
      { "", "1", "2", NULL }, 0, 0, 0, MSG_HELP_MOVE16 },

    /* the Speed page's last row (see V_NOMEM): safe parts is the default */
    { "RadeonGLNoMemory", PG_SPEED, PK_CYCLE, MSG_LBL_NOMEM,
      3, { MSG_CHO_SAFE, MSG_CHO_TEXTURES_TOO, MSG_CHO_OFF },
      { "", "7", "0", NULL }, 0, 0, 0, MSG_HELP_NOMEM }
};

struct PState PV_State[PV_COUNT];
char PV_Leftover[PV_LEFTOVER][PV_NAME];
LONG PV_Leftovers;

/* --- strings ------------------------------------------------------------------------------ */

ULONG PS_Len(const char *s)
{
    ULONG n;

    for (n = 0; s[n] != 0; n++)
        ;
    return n;
}

void PS_Copy(char *d, const char *s, ULONG max)
{
    ULONG i;

    for (i = 0; i + 1 < max && s[i] != 0; i++)
        d[i] = s[i];
    d[i] = 0;
}

void PS_Cat(char *d, const char *s, ULONG max)
{
    ULONG n;

    n = PS_Len(d);
    if (n < max)
        PS_Copy(d + n, s, max - n);
}

static char Up(char c)
{
    return (char) ((c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c);
}

BOOL PS_Same(const char *a, const char *b)
{
    while (*a != 0 && Up(*a) == Up(*b))
    {
        a++;
        b++;
    }
    return (BOOL) (*a == 0 && *b == 0);
}

BOOL PS_Prefix(const char *s, const char *p)
{
    while (*p != 0 && Up(*s) == Up(*p))
    {
        s++;
        p++;
    }
    return (BOOL) (*p == 0);
}

void PS_Num(char *d, LONG v)
{
    char t[12];
    LONG i;
    LONG n;
    ULONG u;

    n = 0;
    u = (v < 0) ? (ULONG) -v : (ULONG) v;
    do
    {
        t[n++] = (char) ('0' + u % 10);
        u /= 10;
    } while (u != 0 && n < 11);
    i = 0;
    if (v < 0)
        d[i++] = '-';
    while (n > 0)
        d[i++] = t[--n];
    d[i] = 0;
}

/* leading digits (a sign first allowed); ok: there were digits */
LONG PS_Atol(const char *s, BOOL *ok)
{
    LONG v;
    LONG sign;
    ULONG i;

    v = 0;
    sign = 1;
    i = 0;
    if (s[0] == '-' || s[0] == '+')
    {
        sign = (s[0] == '-') ? -1 : 1;
        i = 1;
    }
    *ok = (BOOL) (s[i] >= '0' && s[i] <= '9');
    for (; s[i] >= '0' && s[i] <= '9'; i++)
        v = v * 10 + (s[i] - '0');
    return sign * v;
}

/* --- the gadget view of a value ------------------------------------------------------------- */

static LONG Entries(LONG i)
{
    return (LONG) PV_Table[i].nch;
}

/* a value no entry names: an entry of its own, last */
static LONG Outside(LONG i, const char *t)
{
    struct PState *st;

    st = &PV_State[i];
    PS_Copy(st->otext, t, sizeof(st->otext));
    PS_Copy(st->olabel, t, sizeof(st->olabel));
    PS_Cat(st->olabel, PS_Str(MSG_SET_OUTSIDE), sizeof(st->olabel));
    st->nchoices = Entries(i) + 1;
    return Entries(i);
}

/* the entry whose text is t (numbers compared as numbers), -1 for none */
static LONG Match(LONG i, const char *t)
{
    LONG c;

    for (c = 0; c < Entries(i); c++)
        if (PV_Table[i].texts[c] != NULL && PV_Table[i].texts[c][0] != 0 && PS_Same(PV_Table[i].texts[c], t))
            return c;
    return -1;
}

void PV_FromText(LONG i, const char *t)
{
    const struct PVar *v;
    struct PState *st;
    LONG n;
    LONG c;
    BOOL ok;

    v = &PV_Table[i];
    st = &PV_State[i];
    st->otext[0] = 0;
    st->olabel[0] = 0;
    st->nchoices = Entries(i);
    st->choice = 0;
    st->number = v->ndef;
    st->str[0] = 0;
    n = PS_Atol(t, &ok);
    switch (i)
    {
    case V_BUFFERS:             /* cardflip.c EnvBuffers: 1 or 2 copy, 3 three */
        st->choice = (t[0] == '1' || t[0] == '2') ? 1 : (t[0] == '3') ? 2 : 0;
        break;
    case V_FLIP:                /* EnvFlip: c... ChangeScreenBuffer; csbnowait (EnvCsbPipe) offered no more */
        if ((t[0] == 'c' || t[0] == 'C') && PS_Len(t) > 3 && (t[3] == 'n' || t[3] == 'N'))
            st->choice = Outside(i, t);
        else
            st->choice = (t[0] == 'c' || t[0] == 'C') ? 1 : 0;
        break;
    case V_HELPER:              /* HelperPri: a sign and one digit, else the default */
        if (!ok)
            st->choice = 0;
        else if (n == -1)
            st->choice = 1;
        else if (n == 0)
            st->choice = 2;
        else if (n == 1)
            st->choice = 3;
        else
            st->choice = Outside(i, t);
        break;
    case V_DPRIO:               /* rgl.c: h... high, digits a critical point (at most 127) */
        if (t[0] == 'h' || t[0] == 'H')
            st->choice = 1;
        else if (t[0] >= '0' && t[0] <= '9')
        {
            st->choice = 2;
            st->number = (n > 127) ? 127 : n;
        }
        break;
    case V_SUPER:               /* rglss.c Want: 2x2 (or 4), 1x2 */
        if ((t[0] == '2' && (t[1] == 'x' || t[1] == 'X') && t[2] == '2') || (t[0] == '4' && t[1] == 0))
            st->choice = 1;
        else if (t[0] == '1' && (t[1] == 'x' || t[1] == 'X') && t[2] == '2')
            st->choice = 2;
        break;
    case V_CHECK:               /* 0 off, anything else (unset too) on */
    case V_OVERLAP:
    case V_LOCKED:
    case V_PREWAIT:
        st->choice = (t[0] == '0') ? 0 : 1;
        break;
    case V_PPWAIT:              /* cardwait.c EnvNum: 0 off, a number on (the default 4) */
    case V_BLEND:
        st->choice = (ok && n == 0) ? 0 : 1;
        break;
    case V_DIRECT:              /* 1 on, else off */
        st->choice = (t[0] == '1') ? 1 : 0;
        break;
    case V_UCACHE:              /* rgl.c: 0 off, 1..256 MB fixed, else it grows */
        if (ok && n == 0)
            st->choice = 1;
        else if (ok && n > 0 && n <= 256)
        {
            st->choice = 2;
            st->number = n;
        }
        break;
    case V_HEAP:                /* rgl.c: digits, 0 or none the default */
        if (ok && n > 0)
        {
            c = Match(i, t);
            st->choice = (c >= 0) ? c : Outside(i, t);
        }
        break;
    case V_WATCHDOG:            /* EnvNum: digits, else the default */
    case V_SLEEP:
        if (ok && n >= 0)
            st->number = (n > v->nmax) ? v->nmax : n;
        break;
    case V_CARD:                /* rgl.c: n... the null card, r... the Radeon only */
        st->choice = (t[0] == 'r' || t[0] == 'R') ? 1 : (t[0] == 'n' || t[0] == 'N') ? 2 : 0;
        break;
    case V_LOG:                 /* a path; NIL: none */
        if (t[0] == 0 || PS_Same(t, LOG_DEFAULT) || PS_Same(t, "default"))
            st->choice = 0;
        else if (PS_Same(t, "NIL:"))
            st->choice = 1;
        else
        {
            st->choice = 2;
            PS_Copy(st->str, t, sizeof(st->str));
        }
        break;
    case V_SERIAL:              /* EnvNum: 1, 2 (0 or none off) */
        if (ok && n == 1)
            st->choice = 1;
        else if (ok && n == 2)
            st->choice = 2;
        else if (ok && n > 2)
            st->choice = Outside(i, t);
        break;
    case V_MOVE16:              /* rgl.c: 1 or 2, else off */
        st->choice = (t[0] == '1') ? 1 : (t[0] == '2') ? 2 : 0;
        break;
    case V_NOMEM:               /* cardmem.c Wanted: the leading digits (no sign, no blank), their
                                 * low three bits: 1 screen, 2 back buffer, 4 heap; none (not set,
                                 * "default"): the safe parts, 3. 3, 7 and 0 are the entries; 1, 2,
                                 * 4, 5 and 6 (some of the parts) get an entry of their own */
        if (t[0] >= '0' && t[0] <= '9')
        {
            ULONG w;
            LONG k;

            w = 0;
            for (k = 0; t[k] >= '0' && t[k] <= '9'; k++)
                w = w * 10 + (ULONG) (t[k] - '0');
            w &= 7;
            if (w == 7)
                st->choice = 1;
            else if (w == 0)
                st->choice = 2;
            else if (w != 3)
                st->choice = Outside(i, t);
        }
        break;
    default:
        break;
    }
}

void PV_ToText(LONG i)
{
    const struct PVar *v;
    struct PState *st;

    v = &PV_Table[i];
    st = &PV_State[i];
    st->text[0] = 0;
    switch (v->kind)
    {
    case PK_CHECK:
        PS_Copy(st->text, v->texts[st->choice ? 1 : 0], sizeof(st->text));
        break;
    case PK_NUMBER:
        if (st->number != v->ndef)
            PS_Num(st->text, st->number);
        break;
    case PK_CYCNUM:
        if (st->choice == Entries(i) - 1)
            PS_Num(st->text, st->number);
        else
            PS_Copy(st->text, v->texts[st->choice], sizeof(st->text));
        break;
    case PK_CYCSTR:
        if (st->choice == Entries(i) - 1)
            PS_Copy(st->text, st->str, sizeof(st->text));    /* an empty path: the default */
        else
            PS_Copy(st->text, v->texts[st->choice], sizeof(st->text));
        break;
    default:                    /* PK_CYCLE */
        if (st->choice >= Entries(i))
            PS_Copy(st->text, st->otext, sizeof(st->text));
        else
            PS_Copy(st->text, v->texts[st->choice], sizeof(st->text));
        break;
    }
}

const char *PV_Label(LONG i, LONG c)
{
    if (c >= Entries(i))
        return PV_State[i].olabel;
    return PS_Str(PV_Table[i].choices[c]);
}

BOOL PV_NumberOn(LONG i)
{
    return (BOOL) ((PV_Table[i].kind == PK_CYCNUM || PV_Table[i].kind == PK_CYCSTR)
                   && PV_State[i].choice == Entries(i) - 1);
}

LONG PV_RowWidth(LONG i, LONG text_w, LONG num_w, LONG gap)
{
    text_w += PV_CYCLE_ROOM;
    if (PV_Table[i].kind == PK_CYCNUM)
        text_w += num_w + gap;
    return text_w;
}

LONG PV_CycleWidth(LONG i, LONG row_w, LONG num_w, LONG gap)
{
    return (PV_Table[i].kind == PK_CYCNUM) ? row_w - num_w - gap : row_w;
}

void PV_SetChoice(LONG i, LONG c)
{
    PV_State[i].choice = c;
    PV_State[i].touched = TRUE;
    PV_ToText(i);
}

void PV_SetNumber(LONG i, LONG n)
{
    const struct PVar *v;

    v = &PV_Table[i];
    if (n < v->nmin)
        n = v->nmin;
    if (n > v->nmax)
        n = v->nmax;
    PV_State[i].number = n;
    PV_State[i].touched = TRUE;
    PV_ToText(i);
}

void PV_SetString(LONG i, const char *s)
{
    PS_Copy(PV_State[i].str, s, sizeof(PV_State[i].str));
    PV_State[i].touched = TRUE;
    PV_ToText(i);
}

/* --- loading -------------------------------------------------------------------------------- */

static void Path(char *d, const char *dir, const char *name)
{
    PS_Copy(d, dir, 64);
    PS_Cat(d, name, 64);
}

/* a variable's file, its trailing line end and blanks cut off */
static BOOL ReadVar(const char *dir, const char *name, char *buf)
{
    char p[64];
    LONG n;

    Path(p, dir, name);
    n = PD_Read(p, buf, PV_TEXT - 1);
    if (n < 0)
    {
        buf[0] = 0;
        return FALSE;
    }
    buf[n] = 0;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = 0;
    return TRUE;
}

static BOOL Known(const char *name)
{
    LONG i;

    for (i = 0; i < PV_COUNT; i++)
        if (PS_Same(PV_Table[i].name, name))
            return TRUE;
    return FALSE;
}

static void AddLeftover(const char *name)
{
    LONG i;

    if (!PS_Prefix(name, "RadeonGL") || Known(name))
        return;
    for (i = 0; i < PV_Leftovers; i++)
        if (PS_Same(PV_Leftover[i], name))
            return;
    if (PV_Leftovers < PV_LEFTOVER)
        PS_Copy(PV_Leftover[PV_Leftovers++], name, PV_NAME);
}

void PV_Load(void)
{
    struct PState *st;
    LONG i;

    for (i = 0; i < PV_COUNT; i++)
    {
        st = &PV_State[i];
        st->had_saved = ReadVar("ENVARC:", PV_Table[i].name, st->saved);
        st->had_start = ReadVar("ENV:", PV_Table[i].name, st->start);
        PS_Copy(st->text, st->start, sizeof(st->text));
        st->touched = FALSE;
        PV_FromText(i, st->text);
    }
    PV_Leftovers = 0;
    PD_Scan("ENV:", AddLeftover);
    PD_Scan("ENVARC:", AddLeftover);
}

/* --- the Edit menu ---------------------------------------------------------------------------- */

static void Become(LONG i, const char *t, BOOL touched)
{
    struct PState *st;

    st = &PV_State[i];
    PS_Copy(st->text, t, sizeof(st->text));
    st->touched = touched;
    PV_FromText(i, st->text);
}

void PV_ResetDefaults(void)
{
    LONG i;

    for (i = 0; i < PV_COUNT; i++)
        Become(i, "", (BOOL) (PV_State[i].had_start || PV_State[i].text[0] != 0));
}

void PV_LastSaved(void)
{
    struct PState *st;
    LONG i;

    for (i = 0; i < PV_COUNT; i++)
    {
        st = &PV_State[i];
        Become(i, st->had_saved ? st->saved : "",
               (BOOL) (st->had_saved != st->had_start || !PS_Same(st->saved, st->start)));
    }
}

void PV_Restore(void)
{
    LONG i;

    for (i = 0; i < PV_COUNT; i++)
        Become(i, PV_State[i].start, FALSE);
}

/* --- Use and Save ------------------------------------------------------------------------------- */

static const char *DefaultWord(LONG i)
{
    return (i == V_LOG) ? LOG_DEFAULT : "default";
}

static BOOL WriteOne(LONG i, BOOL save)
{
    struct PState *st;
    char env[64];
    char arc[64];

    st = &PV_State[i];
    Path(env, "ENV:", PV_Table[i].name);
    Path(arc, "ENVARC:", PV_Table[i].name);
    if (st->text[0] != 0)
    {
        if (save && !PD_Write(arc, st->text))
            return FALSE;
        return PD_Write(env, st->text);
    }
    /* the default: ENVARC:'s first (3.2's link), then ENV:'s */
    if (save && PD_Exists(arc) && !PD_Delete(arc))
        return FALSE;
    if (PD_Exists(arc))             /* Use over a saved value: it would show through */
        return PD_Write(env, DefaultWord(i));
    if (PD_Exists(env))
        (void) PD_Delete(env);
    if (PD_Exists(env))             /* the link showed something through */
        return PD_Write(env, DefaultWord(i));
    return TRUE;
}

/* Save of a setting the window did not change, but which ENVARC: holds
 * otherwise (Used earlier, never saved): ENVARC: takes what is shown */
static BOOL SaveShown(LONG i)
{
    struct PState *st;
    char arc[64];

    st = &PV_State[i];
    Path(arc, "ENVARC:", PV_Table[i].name);
    if (st->text[0] != 0)
        return PD_Write(arc, st->text);
    if (PD_Exists(arc))
        return PD_Delete(arc);
    return TRUE;
}

LONG PV_Write(BOOL save)
{
    struct PState *st;
    LONG i;
    LONG n;

    n = 0;
    for (i = 0; i < PV_COUNT; i++)
    {
        st = &PV_State[i];
        if (st->touched)
        {
            if (!WriteOne(i, save))
                return -1;
            n++;
        }
        else if (save && ((st->text[0] != 0) != st->had_saved || !PS_Same(st->text, st->saved)))
        {
            if (!SaveShown(i))
                return -1;
            n++;
        }
    }
    return n;
}

LONG PV_RemoveLeftovers(void)
{
    char env[64];
    char arc[64];
    LONG i;
    LONG n;

    n = 0;
    for (i = 0; i < PV_Leftovers; i++)
    {
        Path(env, "ENV:", PV_Leftover[i]);
        Path(arc, "ENVARC:", PV_Leftover[i]);
        if (PD_Exists(arc) && !PD_Delete(arc))
            return -1;
        if (PD_Exists(env) && !PD_Delete(env))
            return -1;
        n++;
    }
    PV_Leftovers = 0;
    return n;
}

/* --- presets: RadeonGLxxx=value lines ("RadeonGLxxx=" the default) ------------------------------- */

static char keep[PV_KEEP][PV_NAME + PV_TEXT];   /* RadeonGL lines of other names, for Save As */
static LONG nkeep;

/* one line "name=value": a setting of the window, or kept */
static BOOL PresetLine(char *line)
{
    char *eq;
    LONG i;

    for (eq = line; *eq != 0 && *eq != '='; eq++)
        ;
    if (*eq != '=' || !PS_Prefix(line, "RadeonGL"))
        return FALSE;
    *eq = 0;
    for (i = 0; i < PV_COUNT; i++)
        if (PS_Same(PV_Table[i].name, line))
        {
            Become(i, eq + 1, (BOOL) (!PS_Same(eq + 1, PV_State[i].start)
                                      || (eq[1] != 0) != PV_State[i].had_start));
            return TRUE;
        }
    *eq = '=';
    if (nkeep < PV_KEEP)
        PS_Copy(keep[nkeep++], line, sizeof(keep[0]));
    return FALSE;
}

LONG PV_LoadPreset(const char *path)
{
    static char buf[PV_PRESET + 1];
    char *s;
    char *e;
    LONG n;
    LONG got;

    n = PD_Read(path, buf, PV_PRESET);
    if (n < 0)
        return -1;
    buf[n] = 0;
    nkeep = 0;
    got = 0;
    for (s = buf; *s != 0; s = e)
    {
        for (e = s; *e != 0 && *e != '\n'; e++)
            ;
        if (*e == '\n')
            *e++ = 0;
        n = (LONG) PS_Len(s);
        while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
            s[--n] = 0;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s == ';' || *s == '#' || *s == 0)
            continue;
        if (PresetLine(s))
            got++;
    }
    return got;
}

BOOL PV_SavePreset(const char *path)
{
    static char buf[PV_PRESET + 1];
    LONG i;

    PS_Copy(buf, "; RadeonGL preferences (SYS:Prefs/RadeonGL): a setting a line, empty = the default\n",
            sizeof(buf));
    for (i = 0; i < PV_COUNT; i++)
    {
        PS_Cat(buf, PV_Table[i].name, sizeof(buf));
        PS_Cat(buf, "=", sizeof(buf));
        PS_Cat(buf, PV_State[i].text, sizeof(buf));
        PS_Cat(buf, "\n", sizeof(buf));
    }
    for (i = 0; i < nkeep; i++)
    {
        PS_Cat(buf, keep[i], sizeof(buf));
        PS_Cat(buf, "\n", sizeof(buf));
    }
    return PD_Write(path, buf);
}
