/*
 * test_prefs.c -- the RadeonGL preferences editor's model (src/prefs/
 * rgpvars.c) against a fake ENV: and ENVARC: (2026-12-01).
 *
 * The fake can behave as AmigaOS 3.2's ENV: link onto ENVARC: (link = 1):
 * a deleted ENV: file lets ENVARC:'s show through (memory
 * env-link-delete-rename). Checked: every value is read as the library
 * reads it; Use and Save write only what changed, delete defaults, and
 * never let a saved value show through a default that was Used; leftover
 * test variables are listed and removed; a value set outside the editor
 * survives when it is not touched.
 */

#include <string.h>
#include "testkit.h"
#include "../../src/prefs/rgprefs.h"

/* --- the fake files ------------------------------------------------------------------------- */

#define FILES 64

struct FFile
{
    char path[64];
    char text[PV_PRESET + 1];
    int used;
};

static struct FFile files[FILES];
static int link_mode;           /* 3.2: ENV: shows ENVARC: through a delete */
static int writes;
static int deletes;

static struct FFile *Find(const char *path)
{
    int i;

    for (i = 0; i < FILES; i++)
        if (files[i].used && strcmp(files[i].path, path) == 0)
            return &files[i];
    return NULL;
}

static void Put(const char *path, const char *text)
{
    struct FFile *f;
    int i;

    f = Find(path);
    for (i = 0; f == NULL && i < FILES; i++)
        if (!files[i].used)
            f = &files[i];
    f->used = 1;
    strcpy(f->path, path);
    strcpy(f->text, text);
}

static void Reset(int link)
{
    memset(files, 0, sizeof(files));
    link_mode = link;
    writes = 0;
    deletes = 0;
}

static const char *Get(const char *path)
{
    struct FFile *f;

    f = Find(path);
    return f ? f->text : NULL;
}

LONG PD_Read(const char *path, char *buf, LONG max)
{
    const char *t;
    LONG n;

    t = Get(path);
    if (t == NULL)
        return -1;
    n = (LONG) strlen(t);
    if (n > max)
        n = max;
    memcpy(buf, t, (size_t) n);
    return n;
}

BOOL PD_Write(const char *path, const char *text)
{
    writes++;
    Put(path, text);
    return TRUE;
}

BOOL PD_Delete(const char *path)
{
    struct FFile *f;
    char arc[64];

    deletes++;
    f = Find(path);
    if (f == NULL)
        return FALSE;
    f->used = 0;
    /* 3.2's link: ENVARC:'s file shows through under the same name */
    if (link_mode && strncmp(path, "ENV:", 4) == 0)
    {
        strcpy(arc, "ENVARC:");
        strcat(arc, path + 4);
        if (Get(arc) != NULL)
            Put(path, Get(arc));
    }
    return TRUE;
}

BOOL PD_Exists(const char *path)
{
    return (BOOL) (Find(path) != NULL);
}

void PD_Scan(const char *dir, void (*f)(const char *name))
{
    int i;
    size_t n;

    n = strlen(dir);
    for (i = 0; i < FILES; i++)
        if (files[i].used && strncmp(files[i].path, dir, n) == 0 && PS_Prefix(files[i].path + n, "RadeonGL"))
            f(files[i].path + n);
}

/* the strings: English built in (rgplocale.c's catalog is the Amiga's) */
const char *PS_Str(LONG id)
{
    return (id >= 0 && id < MSG_COUNT) ? PS_Builtin[id] : "";
}

/* --- helpers -------------------------------------------------------------------------------- */

static LONG Index(const char *name)
{
    LONG i;

    for (i = 0; i < PV_COUNT; i++)
        if (strcmp(PV_Table[i].name, name) == 0)
            return i;
    return -1;
}

static int StrIs(const char *got, const char *want)
{
    if (got == NULL || want == NULL)
        return got == want;
    return strcmp(got, want) == 0;
}

#define CHECK_STR(got, want) \
    do { const char *g_ = (got), *w_ = (want); tk_run++; if (!StrIs(g_, w_)) { tk_fail++; \
        printf("FAIL %s:%d: %s = \"%s\", want \"%s\"\n", __FILE__, __LINE__, #got, \
               g_ ? g_ : "(none)", w_ ? w_ : "(none)"); } } while (0)

/* what the window shows for a value: the entry (cycles, checkboxes) or the number */
static LONG ChoiceOf(const char *name, const char *text)
{
    LONG i;

    i = Index(name);
    PV_FromText(i, text);
    return PV_State[i].choice;
}

static LONG NumberOf(const char *name, const char *text)
{
    LONG i;

    i = Index(name);
    PV_FromText(i, text);
    return PV_State[i].number;
}

/* --- the tests ------------------------------------------------------------------------------- */

static void TestParse(void)
{
    /* the words the editor writes for a default must read as the default everywhere */
    LONG i;

    for (i = 0; i < PV_COUNT; i++)
    {
        PV_FromText(i, "");
        {
            LONG c0 = PV_State[i].choice, n0 = PV_State[i].number;

            PV_FromText(i, (strcmp(PV_Table[i].name, "RadeonGLLog") == 0) ? "PROGDIR:radeongl.log" : "default");
            CHECK_INT(PV_State[i].choice, c0);
            CHECK_INT(PV_State[i].number, n0);
            CHECK_INT(PV_State[i].otext[0], 0);
        }
    }
    CHECK_INT(ChoiceOf("RadeonGLBuffers", "program"), 0);
    CHECK_INT(ChoiceOf("RadeonGLBuffers", "2"), 1);
    CHECK_INT(ChoiceOf("RadeonGLBuffers", "1"), 1);
    CHECK_INT(ChoiceOf("RadeonGLBuffers", "3"), 2);
    CHECK_INT(ChoiceOf("RadeonGLFlip", "pan"), 0);
    CHECK_INT(ChoiceOf("RadeonGLFlip", "csb"), 1);
    CHECK_INT(ChoiceOf("RadeonGLFlip", "CSB"), 1);
    CHECK_INT(ChoiceOf("RadeonGLFlip", "csbnowait"), 2);        /* the outside entry */
    CHECK_STR(PV_Label(Index("RadeonGLFlip"), 2), "csbnowait (set outside)");
    CHECK_INT(PV_State[Index("RadeonGLFlip")].nchoices, 3);
    CHECK_INT(ChoiceOf("RadeonGLHelperPri", "-1"), 1);
    CHECK_INT(ChoiceOf("RadeonGLHelperPri", "0"), 2);
    CHECK_INT(ChoiceOf("RadeonGLHelperPri", "+1"), 3);
    CHECK_INT(ChoiceOf("RadeonGLHelperPri", "1"), 3);
    CHECK_INT(ChoiceOf("RadeonGLHelperPri", "5"), 4);           /* outside */
    CHECK_INT(ChoiceOf("RadeonGLDisplayPriority", "driver"), 0);
    CHECK_INT(ChoiceOf("RadeonGLDisplayPriority", "High"), 1);
    CHECK_INT(ChoiceOf("RadeonGLDisplayPriority", "40"), 2);
    CHECK_INT(NumberOf("RadeonGLDisplayPriority", "40"), 40);
    CHECK_INT(NumberOf("RadeonGLDisplayPriority", "300"), 127);
    CHECK_INT(ChoiceOf("RadeonGLSupersample", "2x2"), 1);
    CHECK_INT(ChoiceOf("RadeonGLSupersample", "4"), 1);
    CHECK_INT(ChoiceOf("RadeonGLSupersample", "1X2"), 2);
    CHECK_INT(ChoiceOf("RadeonGLSupersample", "0"), 0);
    CHECK_INT(ChoiceOf("RadeonGLCheck", "0"), 0);
    CHECK_INT(ChoiceOf("RadeonGLCheck", "1"), 1);
    CHECK_INT(ChoiceOf("RadeonGLCheck", ""), 1);
    CHECK_INT(ChoiceOf("RadeonGLDirect", "1"), 1);
    CHECK_INT(ChoiceOf("RadeonGLDirect", ""), 0);
    CHECK_INT(ChoiceOf("RadeonGLPpWait", "0"), 0);
    CHECK_INT(ChoiceOf("RadeonGLPpWait", "4"), 1);
    CHECK_INT(ChoiceOf("RadeonGLUploadCache", "0"), 1);
    CHECK_INT(ChoiceOf("RadeonGLUploadCache", "12"), 2);
    CHECK_INT(NumberOf("RadeonGLUploadCache", "12"), 12);
    CHECK_INT(ChoiceOf("RadeonGLUploadCache", "999"), 0);       /* the library ignores it */
    CHECK_INT(ChoiceOf("RadeonGLHeapMax", "32"), 5);
    CHECK_INT(ChoiceOf("RadeonGLHeapMax", "20"), 6);            /* outside */
    CHECK_INT(NumberOf("RadeonGLWatchdog", "0"), 0);
    CHECK_INT(NumberOf("RadeonGLWatchdog", ""), 50);
    CHECK_INT(NumberOf("RadeonGLWaitSleep", "30000"), 20000);
    CHECK_INT(ChoiceOf("RadeonGLCard", "Radeon"), 1);
    CHECK_INT(ChoiceOf("RadeonGLCard", "null"), 2);
    CHECK_INT(ChoiceOf("RadeonGLLog", "NIL:"), 1);
    CHECK_INT(ChoiceOf("RadeonGLLog", "RAM:x.log"), 2);
    CHECK_STR(PV_State[Index("RadeonGLLog")].str, "RAM:x.log");
    CHECK_INT(ChoiceOf("RadeonGLSerial", "2"), 2);
    CHECK_INT(ChoiceOf("RadeonGLMove16", "1"), 1);
    /* RadeonGLNoMemory (cardmem.c Wanted): not set and no digits first = the safe parts (3);
     * the leading digits' low three bits otherwise: 3 the default's entry, 7 textures too, 0
     * off; a part of the three (1, 2, 4, 5, 6) an entry of its own, as for the other cycles */
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", ""), 0);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "default"), 0);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "3"), 0);            /* the same as the default */
    CHECK_INT(PV_State[Index("RadeonGLNoMemory")].nchoices, 3);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "7"), 1);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "0"), 2);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "15"), 1);           /* masked to 7 */
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "8"), 2);            /* masked to 0 */
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "11"), 0);           /* masked to 3 */
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "7 "), 1);           /* digits, then anything */
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", " 7"), 0);           /* a blank first: no digits */
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "-1"), 0);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "x"), 0);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "1"), 3);            /* outside */
    CHECK_STR(PV_Label(Index("RadeonGLNoMemory"), 3), "1 (set outside)");
    CHECK_INT(PV_State[Index("RadeonGLNoMemory")].nchoices, 4);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "2"), 3);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "4"), 3);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "5"), 3);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "6"), 3);
    CHECK_INT(ChoiceOf("RadeonGLNoMemory", "99999999999"), 1);  /* the library's ULONG wraps: low bits 7 */
}

/* RadeonGLNoMemory on the Speed page, last; what the window writes for its entries */
static void TestNoMemory(void)
{
    LONG nm;
    LONG i;
    LONG last;

    nm = Index("RadeonGLNoMemory");
    CHECK(nm >= 0);
    CHECK_INT(nm, PV_COUNT - 1);
    CHECK_INT(PV_Table[nm].page, PG_SPEED);
    CHECK_INT(PV_Table[nm].kind, PK_CYCLE);
    CHECK_INT(PV_Table[nm].label, MSG_LBL_NOMEM);
    CHECK_INT(PV_Table[nm].help, MSG_HELP_NOMEM);
    /* the window is PV_ROWS rows tall (rgpgui.c: ROWS): every page's rows fit, the Speed page's all */
    for (i = 0; i < PAGES; i++)
    {
        LONG r = 0;
        LONG j;

        for (j = 0; j < PV_COUNT; j++)
            if (PV_Table[j].page == i)
                r += (PV_Table[j].kind == PK_CYCSTR) ? 2 : 1;       /* a path takes a row of its own */
        if (i == PG_TESTING)
            r++;                                                    /* the leftover list's row */
        CHECK(r <= PV_ROWS);
        if (i == PG_SPEED)
            CHECK_INT(r, PV_ROWS);
    }
    /* the page's last row: no variable of the Speed page after it */
    last = -1;
    for (i = 0; i < PV_COUNT; i++)
        if (PV_Table[i].page == PG_SPEED)
            last = i;
    CHECK_INT(last, nm);
    /* the entries: Safe parts, Textures too, Off (the shared word) */
    CHECK_INT(PV_Table[nm].choices[0], MSG_CHO_SAFE);
    CHECK_INT(PV_Table[nm].choices[1], MSG_CHO_TEXTURES_TOO);
    CHECK_INT(PV_Table[nm].choices[2], MSG_CHO_OFF);
    CHECK_STR(PS_Str(MSG_CHO_SAFE), "Safe parts");
    CHECK_STR(PS_Str(MSG_CHO_TEXTURES_TOO), "Textures too");
    CHECK_STR(PS_Str(MSG_CHO_OFF), "Off");
    CHECK_STR(PS_Str(MSG_LBL_NOMEM), "Save _fast RAM");
    /* what each entry writes: nothing, 7, 0 */
    PV_FromText(nm, "");
    PV_SetChoice(nm, 0);
    CHECK_STR(PV_State[nm].text, "");
    PV_SetChoice(nm, 1);
    CHECK_STR(PV_State[nm].text, "7");
    PV_SetChoice(nm, 2);
    CHECK_STR(PV_State[nm].text, "0");
    /* an outside value stays as it was found */
    PV_FromText(nm, "5");
    PV_State[nm].touched = FALSE;
    CHECK_STR(PV_State[nm].otext, "5");
    PV_ToText(nm);
    CHECK_STR(PV_State[nm].text, "5");
    /* the old ids did not move (a catalog of 0.75 still fits): the last of 0.75 and the first new one */
    CHECK_INT(MSG_ASL_SAVE, 122);
    CHECK_INT(MSG_LBL_NOMEM, 123);
}

/* Use and Save of the new row: a default is deleted, 7 and 0 are written, a saved value does not show
 * through a default that was Used */
static void TestNoMemoryFiles(int link)
{
    LONG nm;

    Reset(link);
    nm = Index("RadeonGLNoMemory");
    Put("ENVARC:RadeonGLNoMemory", "7");
    Put("ENV:RadeonGLNoMemory", "7");
    PV_Load();
    CHECK_INT(PV_State[nm].choice, 1);
    CHECK_INT(PV_Write(TRUE), 0);                       /* untouched: nothing written */
    /* Use of the default over the saved 7: the word "default", not a delete */
    PV_SetChoice(nm, 0);
    CHECK_INT(PV_Write(FALSE), 1);
    CHECK_STR(Get("ENV:RadeonGLNoMemory"), "default");
    CHECK_STR(Get("ENVARC:RadeonGLNoMemory"), "7");
    PV_FromText(nm, "default");
    CHECK_INT(PV_State[nm].choice, 0);
    /* Save of the default: both files gone */
    PV_SetChoice(nm, 0);
    CHECK_INT(PV_Write(TRUE), 1);
    CHECK_STR(Get("ENVARC:RadeonGLNoMemory"), NULL);
    CHECK_STR(Get("ENV:RadeonGLNoMemory"), NULL);
    /* Off, saved */
    PV_SetChoice(nm, 2);
    CHECK_INT(PV_Write(TRUE), 1);
    CHECK_STR(Get("ENVARC:RadeonGLNoMemory"), "0");
    CHECK_STR(Get("ENV:RadeonGLNoMemory"), "0");
    /* a 3 set by hand, untouched: it stays 3 on disk and shows the default */
    Reset(link);
    Put("ENV:RadeonGLNoMemory", "3");
    Put("ENVARC:RadeonGLNoMemory", "3");
    PV_Load();
    CHECK_INT(PV_State[nm].choice, 0);
    CHECK_INT(PV_Write(TRUE), 0);
    CHECK_STR(Get("ENV:RadeonGLNoMemory"), "3");
    CHECK_STR(Get("ENVARC:RadeonGLNoMemory"), "3");
}

/* every entry's text reads back as that entry */
static void TestRoundTrip(void)
{
    LONG i;
    LONG c;

    for (i = 0; i < PV_COUNT; i++)
    {
        const struct PVar *v = &PV_Table[i];

        if (v->kind == PK_NUMBER)
        {
            PV_FromText(i, "");
            PV_SetNumber(i, v->nmax);
            PV_FromText(i, PV_State[i].text);
            CHECK_INT(PV_State[i].number, v->nmax);
            continue;
        }
        for (c = 0; c < PV_CHOICES && (v->kind == PK_CHECK ? c < 2 : c < (LONG) v->nch); c++)
        {
            PV_FromText(i, "");
            if (v->kind == PK_CYCSTR)
                PS_Copy(PV_State[i].str, "RAM:t.log", PV_TEXT);
            if (v->kind == PK_CYCNUM)
                PV_State[i].number = v->nmax;
            PV_SetChoice(i, c);
            PV_FromText(i, PV_State[i].text);
            if (PV_State[i].choice != c)
                printf("round trip: %s entry %ld -> \"%s\" -> %ld\n", v->name, (long) c,
                       PV_State[i].text, (long) PV_State[i].choice);
            CHECK_INT(PV_State[i].choice, c);
        }
    }
}

static void TestUseSave(int link)
{
    LONG check;
    LONG wd;
    LONG flip;
    LONG log;

    Reset(link);
    check = Index("RadeonGLCheck");
    wd = Index("RadeonGLWatchdog");
    flip = Index("RadeonGLFlip");
    log = Index("RadeonGLLog");
    /* the installer's "do not check", saved; a test switch left; csbnowait set by hand */
    Put("ENVARC:RadeonGLCheck", "0");
    Put("ENV:RadeonGLCheck", "0");
    Put("ENV:RadeonGLTestHang", "1");
    Put("ENVARC:RadeonGLTestHang", "1");
    Put("ENV:RadeonGLFlip", "csbnowait\n");
    Put("ENVARC:RadeonGLLog", "RAM:a.log");
    Put("ENV:RadeonGLLog", "RAM:a.log");
    PV_Load();
    CHECK_INT(PV_State[check].choice, 0);
    CHECK_INT(PV_State[flip].choice, 2);
    CHECK_STR(PV_State[flip].text, "csbnowait");        /* the line end cut off */
    CHECK_INT(PV_Leftovers, 1);
    CHECK_STR(PV_Leftover[0], "RadeonGLTestHang");

    /* nothing touched: nothing written */
    CHECK_INT(PV_Write(FALSE), 0);
    CHECK_INT(writes, 0);
    CHECK_INT(deletes, 0);

    /* Use: the checker back on (the default) over the saved "0" -> "default", not a delete */
    PV_SetChoice(check, 1);
    PV_SetNumber(wd, 100);
    CHECK_INT(PV_Write(FALSE), 2);
    CHECK_STR(Get("ENV:RadeonGLCheck"), "default");
    CHECK_STR(Get("ENVARC:RadeonGLCheck"), "0");
    CHECK_STR(Get("ENV:RadeonGLWatchdog"), "100");
    CHECK_STR(Get("ENVARC:RadeonGLWatchdog"), NULL);
    CHECK_STR(Get("ENV:RadeonGLFlip"), "csbnowait\n");  /* untouched: its bytes as they were */

    /* Save of the same: the defaults deleted, ENVARC: first; the value in both;
     * and what the window shows untouched but ENVARC: lacks (csbnowait, Used) */
    CHECK_INT(PV_Write(TRUE), 3);
    CHECK_STR(Get("ENVARC:RadeonGLFlip"), "csbnowait");
    CHECK_STR(Get("ENVARC:RadeonGLCheck"), NULL);
    CHECK_STR(Get("ENV:RadeonGLCheck"), NULL);
    CHECK_STR(Get("ENVARC:RadeonGLWatchdog"), "100");
    CHECK_STR(Get("ENV:RadeonGLWatchdog"), "100");

    /* the log path back to its default: Use writes the default path (a path, not "default") */
    PV_SetChoice(log, 0);
    CHECK_INT(PV_Write(FALSE), 3);
    CHECK_STR(Get("ENV:RadeonGLLog"), "PROGDIR:radeongl.log");
    CHECK_STR(Get("ENVARC:RadeonGLLog"), "RAM:a.log");

    /* leftovers: removed from both */
    CHECK_INT(PV_RemoveLeftovers(), 1);
    CHECK_STR(Get("ENV:RadeonGLTestHang"), NULL);
    CHECK_STR(Get("ENVARC:RadeonGLTestHang"), NULL);
}

static void TestEditMenu(void)
{
    LONG su;

    Reset(1);
    su = Index("RadeonGLSupersample");
    Put("ENVARC:RadeonGLSupersample", "2x2");
    Put("ENV:RadeonGLSupersample", "1x2");          /* Used, not saved */
    PV_Load();
    CHECK_INT(PV_State[su].choice, 2);
    PV_LastSaved();
    CHECK_INT(PV_State[su].choice, 1);
    CHECK(PV_State[su].touched);
    PV_Restore();
    CHECK_INT(PV_State[su].choice, 2);
    CHECK(!PV_State[su].touched);
    PV_ResetDefaults();
    CHECK_INT(PV_State[su].choice, 0);
    CHECK(PV_State[su].touched);
    CHECK_INT(PV_Write(FALSE), 1);
    CHECK_STR(Get("ENV:RadeonGLSupersample"), "default");   /* the saved 2x2 must not show through */
    CHECK_STR(Get("ENVARC:RadeonGLSupersample"), "2x2");
}

static void TestPresets(void)
{
    LONG su;
    LONG wd;

    Reset(0);
    su = Index("RadeonGLSupersample");
    wd = Index("RadeonGLWatchdog");
    Put("ENV:RadeonGLWatchdog", "80");
    Put("RAM:fast.prefs", "; a tester's preset\r\nRadeonGLSupersample=2x2\n  RadeonGLWatchdog=\nRadeonGLTc4=1\nOther=1\n");
    PV_Load();
    CHECK_INT(PV_LoadPreset("RAM:fast.prefs"), 2);
    CHECK_INT(PV_LoadPreset("RAM:none.prefs"), -1);
    CHECK_INT(PV_State[su].choice, 1);
    CHECK(PV_State[su].touched);
    CHECK_INT(PV_State[wd].number, 50);         /* "=": the default */
    CHECK(PV_State[wd].touched);                /* ENV: had 80: it goes */
    CHECK_INT(PV_Write(FALSE), 2);
    CHECK_STR(Get("ENV:RadeonGLSupersample"), "2x2");
    CHECK_STR(Get("ENV:RadeonGLWatchdog"), NULL);
    /* Save As: all 21, and the RadeonGL line it did not know kept */
    CHECK(PV_SavePreset("RAM:out.prefs"));
    CHECK(strstr(Get("RAM:out.prefs"), "RadeonGLSupersample=2x2\n") != NULL);
    CHECK(strstr(Get("RAM:out.prefs"), "RadeonGLBuffers=\n") != NULL);
    CHECK(strstr(Get("RAM:out.prefs"), "RadeonGLNoMemory=\n") != NULL);
    CHECK(strstr(Get("RAM:out.prefs"), "RadeonGLTc4=1\n") != NULL);
    CHECK(strstr(Get("RAM:out.prefs"), "Other=1") == NULL);
    /* and back */
    Reset(0);
    Put("RAM:out.prefs", "RadeonGLSupersample=1x2\nRadeonGLBuffers=3\n");
    PV_Load();
    CHECK_INT(PV_LoadPreset("RAM:out.prefs"), 2);
    CHECK_INT(PV_State[su].choice, 2);
    CHECK_INT(PV_State[Index("RadeonGLBuffers")].choice, 2);
}

/* Save stores what the window shows: a value Used earlier and never saved
 * goes to ENVARC: too, untouched (the preset SAVE case: FS-UAE, 2026-12-01) */
static void TestSaveShown(void)
{
    Reset(1);
    Put("ENV:RadeonGLSupersample", "2x2");          /* Used, not saved */
    Put("ENVARC:RadeonGLWatchdog", "90");           /* saved, ENV: lost it (3.2's delete) */
    Put("ENV:RadeonGLCheck", "0");
    Put("ENVARC:RadeonGLCheck", "0");               /* in step: left alone */
    PV_Load();
    CHECK_INT(PV_Write(FALSE), 0);                  /* Use: nothing changed */
    CHECK_INT(PV_Write(TRUE), 2);
    CHECK_STR(Get("ENVARC:RadeonGLSupersample"), "2x2");
    CHECK_STR(Get("ENVARC:RadeonGLWatchdog"), NULL);     /* the window showed the default */
    CHECK_STR(Get("ENVARC:RadeonGLCheck"), "0");
    /* the preset SAVE: equal to ENV:, not to ENVARC: */
    Reset(0);
    Put("ENV:RadeonGLSupersample", "2x2");
    Put("RAM:p", "RadeonGLSupersample=2x2\n");
    PV_Load();
    CHECK_INT(PV_LoadPreset("RAM:p"), 1);
    CHECK_INT(PV_Write(TRUE), 1);
    CHECK_STR(Get("ENVARC:RadeonGLSupersample"), "2x2");
}

/* the window's rows: every cycle holds every one of its entries, also where
 * a number gadget stands beside it (2026-12-23: only the last entry's row
 * was measured with the number, longer entries were cut) */
static void TestWidths(void)
{
    LONG i, c, row, num, cw, tw, fw;

    Reset(0);
    PV_Load();                                  /* the entries */
    CHECK(PV_State[0].nchoices > 0);
    for (fw = 8; fw <= 11; fw += 3)             /* Topaz 8; a large CG font */
    {
        num = 6 * fw + 12;
        for (i = 0; i < PV_COUNT; i++)
            for (c = 0; c < PV_State[i].nchoices; c++)
            {
                /* the entry the widest of all: its own row's width must do */
                tw = (LONG) PS_Len(PV_Label(i, c)) * fw;
                row = PV_RowWidth(i, tw, num, 4);
                cw = PV_CycleWidth(i, row, num, 4);
                CHECK(cw >= tw + PV_CYCLE_ROOM);
                CHECK(cw + ((PV_Table[i].kind == PK_CYCNUM) ? num + 4 : 0) <= row);
            }
    }
}

/* the keys (the underscores of the labels, English): unique on a page together with the three
 * buttons' S, U and C, and never N or M (the German catalog's own rule is checked at its edit:
 * its buttons are S, B and A) */
static void TestKeys(void)
{
    LONG p, i, j;
    char key[PV_COUNT];
    const char *s;

    for (i = 0; i < PV_COUNT; i++)
    {
        key[i] = 0;
        for (s = PS_Str(PV_Table[i].label); *s != 0; s++)
            if (*s == '_' && s[1] != 0)
            {
                key[i] = (char) ((s[1] >= 'A' && s[1] <= 'Z') ? s[1] - 'A' + 'a' : s[1]);
                break;
            }
        CHECK(key[i] != 0);
        CHECK(key[i] != 'n' && key[i] != 'm');
        CHECK(key[i] != 's' && key[i] != 'u' && key[i] != 'c');
    }
    for (p = 0; p < PAGES; p++)
        for (i = 0; i < PV_COUNT; i++)
            for (j = i + 1; j < PV_COUNT; j++)
                if (PV_Table[i].page == p && PV_Table[j].page == p)
                    CHECK(key[i] != key[j]);
}

int main(void)
{
    TestKeys();
    TestWidths();
    TestSaveShown();
    TestPresets();
    TestParse();
    TestNoMemory();
    TestRoundTrip();
    TestUseSave(0);
    TestUseSave(1);
    TestNoMemoryFiles(0);
    TestNoMemoryFiles(1);
    TestEditMenu();
    return tk_done("test_prefs");
}
