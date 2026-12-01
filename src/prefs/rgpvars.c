/*
 * rgpvars.c -- the RadeonGL preferences editor's model: the 20 documented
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

/* the table's order: these indices name variables with their own rules */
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

#define LOG_DEFAULT "PROGDIR:radeongl.log"

const struct PVar PV_Table[PV_COUNT] =
{
    { "RadeonGLBuffers", PG_DISPLAY, PK_CYCLE, "_Buffers",
      { "Program's choice", "Two (copied)", "Three", NULL },
      { "", "2", "3", NULL }, 0, 0, 0,
      "Three: never waits for the beam, no tearing. Two: copied. Default: the program's choice." },
    { "RadeonGLFlip", PG_DISPLAY, PK_CYCLE, "Three buffers b_y",
      { "Pan (ScrollVPort)", "Screen buffers", NULL },
      { "", "csb", NULL }, 0, 0, 0,
      "Pan: one tall screen moved a third at a time, the fastest. Screen buffers: Intuition switches." },
    { "RadeonGLHelperPri", PG_DISPLAY, PK_CYCLE, "_Helper priority",
      { "Default", "-1", "0", "+1", NULL },
      { "", "-1", "0", "+1", NULL }, 0, 0, 0,
      "Default: the program pans itself. A number: a helper task at that priority does it." },
    { "RadeonGLDisplayPriority", PG_DISPLAY, PK_CYCNUM, "_Display priority",
      { "Card driver's", "High", "Point:", NULL },
      { "", "high", NULL }, 0, 127, 0,
      "High: against white pixels at large modes while the Radeon draws. Default: the card driver's." },
    { "RadeonGLSupersample", PG_DISPLAY, PK_CYCLE, "Su_persampling",
      { "Off", "2x2", "1x2", NULL },
      { "", "2x2", "1x2", NULL }, 0, 0, 0,
      "2x2: drawn twice as large and filtered down, smooth edges. 1x2: twice as tall. Default: off." },

    { "RadeonGLCheck", PG_SPEED, PK_CHECK, "Chec_k commands",
      { NULL }, { "0", "", NULL }, 0, 0, 0,
      "Reads every command list before the Radeon runs it. Off is about a fifth faster. Default: on." },
    { "RadeonGLOverlap", PG_SPEED, PK_CHECK, "_Overlap frames",
      { NULL }, { "0", "", NULL }, 0, 0, 0,
      "The Radeon finishes a frame while the 68k builds the next. Default: on." },
    { "RadeonGLLocked", PG_SPEED, PK_CHECK, "_Indexed arrays",
      { NULL }, { "0", "", NULL }, 0, 0, 0,
      "Draws vertex arrays as indexed draws on the card. Off: the slow way. Default: on." },
    { "RadeonGLDirect", PG_SPEED, PK_CHECK, "_Vertices to the card",
      { NULL }, { "", "1", NULL }, 0, 0, 0,
      "Writes each draw's vertices straight into card memory, about 2% faster here. Default: off." },
    { "RadeonGLUploadCache", PG_SPEED, PK_CYCNUM, "Upload c_ache",
      { "Grows", "Off", "Fixed, MB:", NULL },
      { "", "0", NULL }, 1, 256, 8,
      "Keeps vertices a program sends again on the card. Grows from 4 MB; Fixed: that many MB." },
    { "RadeonGLHeapMax", PG_SPEED, PK_CYCLE, "_Texture heap",
      { "Default", "8 MB", "12 MB", "16 MB", "24 MB", "32 MB", NULL },
      { "", "8", "12", "16", "24", "32", NULL }, 0, 0, 0,
      "Card memory for textures. More for 8-bit textures (GLQuake -rgba8). Default: 16 MB." },

    { "RadeonGLWatchdog", PG_WAITS, PK_NUMBER, "_Watchdog, vblanks",
      { NULL }, { NULL }, 0, 1000, 50,
      "Vertical blanks a frame may stand still before the engine is reset. 0: off. Default: 50." },
    { "RadeonGLPreWait", PG_WAITS, PK_CHECK, "Wait _before the lock",
      { NULL }, { "0", "", NULL }, 0, 0, 0,
      "Waits for the last frame before taking the card, with its own time limit. Default: on." },
    { "RadeonGLPpWait", PG_WAITS, PK_CHECK, "Te_xture waits",
      { NULL }, { "0", "", NULL }, 0, 0, 0,
      "Keeps the R200 from hanging when textures change while blending. Default: on." },
    { "RadeonGLBlendWait", PG_WAITS, PK_CHECK, "B_lend waits",
      { NULL }, { "0", "", NULL }, 0, 0, 0,
      "Keeps the R200 from hanging when the blend setup changes. Default: on." },
    { "RadeonGLWaitSleep", PG_WAITS, PK_NUMBER, "Slee_p steps, us",
      { NULL }, { NULL }, 0, 20000, 500,
      "Sleeps in steps of this many microseconds while waiting for the card. 0: spins. Default: 500." },

    { "RadeonGLCard", PG_TESTING, PK_CYCLE, "C_ard",
      { "Radeon, else the null card", "Radeon only", "Null card", NULL },
      { "", "Radeon", "Null", NULL }, 0, 0, 0,
      "Radeon only: refuse with a reason instead of the null card. Null card: never touch the Radeon." },
    { "RadeonGLLog", PG_TESTING, PK_CYCSTR, "_Log file",
      { "Beside the program", "None", "File:", NULL },
      { "", "NIL:", NULL }, 0, 0, 0,
      "Where radeongl.log goes. None writes no log. Default: beside the program." },
    { "RadeonGLSerial", PG_TESTING, PK_CYCLE, "S_erial report",
      { "Off", "Resets", "Resets and alive dots", NULL },
      { "", "1", "2", NULL }, 0, 0, 0,
      "A line at 9600 baud for each engine reset; with dots, one every five seconds." },
    { "RadeonGLMove16", PG_TESTING, PK_CYCLE, "MOVE_16",
      { "Off", "Bursts, cache emptied", "Bursts", NULL },
      { "", "1", "2", NULL }, 0, 0, 0,
      "68060 only: copies in 16-byte bursts. May hang a board that cannot burst. Default: off." }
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
    LONG n;

    for (n = 0; n < PV_CHOICES && PV_Table[i].choices[n] != NULL; n++)
        ;
    return n;
}

/* a value no entry names: an entry of its own, last */
static LONG Outside(LONG i, const char *t)
{
    struct PState *st;

    st = &PV_State[i];
    PS_Copy(st->otext, t, sizeof(st->otext));
    PS_Copy(st->olabel, t, sizeof(st->olabel));
    PS_Cat(st->olabel, " (set outside)", sizeof(st->olabel));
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
    return PV_Table[i].choices[c];
}

BOOL PV_NumberOn(LONG i)
{
    return (BOOL) ((PV_Table[i].kind == PK_CYCNUM || PV_Table[i].kind == PK_CYCSTR)
                   && PV_State[i].choice == Entries(i) - 1);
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

LONG PV_Write(BOOL save)
{
    LONG i;
    LONG n;

    n = 0;
    for (i = 0; i < PV_COUNT; i++)
    {
        if (!PV_State[i].touched)
            continue;
        if (!WriteOne(i, save))
            return -1;
        n++;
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
