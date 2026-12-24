/*
 * rgprefs.h -- RadeonGL's preferences editor (SYS:Prefs/RadeonGL), the
 * shared declarations. docs/concept-prefs-2026-11.md, phase 1 (2026-12-01).
 *
 * The settings are RadeonGL's own environment variables, one file each in
 * ENV: (Use) and ENVARC: (Save) -- what SetEnv writes; there is no prefs
 * file. rgpvars.c holds the table of the 21 documented variables and the
 * model (what the window shows), rgpdos.c the file layer (a host test puts
 * its own under it), rgpgui.c the window, rgpmain.c the start.
 *
 * C89, SAS/C 6.58 and m68k-amigaos-gcc (libnix).
 */
#ifndef RGPREFS_H
#define RGPREFS_H

#include <exec/types.h>
#include "rgpstr.h"

/* the kinds of setting */
#define PK_CYCLE    0       /* a choice from a list */
#define PK_CHECK    1       /* on or off */
#define PK_NUMBER   2       /* a number */
#define PK_CYCNUM   3       /* a choice, the last one with a number beside it */
#define PK_CYCSTR   4       /* a choice, the last one with a text (a path) */

/* the pages (the category list) */
#define PG_DISPLAY  0
#define PG_SPEED    1
#define PG_WAITS    2
#define PG_TESTING  3
#define PAGES       4

#define PV_COUNT    21      /* the documented variables */
#define PV_ROWS     7       /* a page's rows at most: the window is as tall as that (Speed: 7) */
#define PV_CHOICES  7       /* the most a cycle offers (an "outside" value included) */
#define PV_TEXT     128     /* a value's text at most (RadeonGLLog's path) */
#define PV_LEFTOVER 24      /* the leftover names listed at most */
#define PV_NAME     40
#define PV_PRESET   4096    /* a preset file at most */
#define PV_KEEP     16      /* lines of a preset this editor does not know, kept for Save As */

/* one setting: what the table says (constant). Labels, entries and the
 * explanation are message ids (rgpstr.h: the catalog's, else English); the
 * texts written stay as they are. */
struct PVar
{
    const char *name;       /* RadeonGLxxx */
    UBYTE page;
    UBYTE kind;
    UWORD label;            /* with an underscore before its key */
    UWORD nch;              /* entries (cycles) */
    UWORD choices[PV_CHOICES];        /* their labels */
    const char *texts[PV_CHOICES];    /* what each writes ("" = the default) */
    LONG nmin;              /* the number's range and default */
    LONG nmax;
    LONG ndef;
    UWORD help;             /* the explanation, one line, the box wraps it */
};

/* one setting: its state */
struct PState
{
    char start[PV_TEXT];    /* ENV:'s text at start ("" = not set) */
    char saved[PV_TEXT];    /* ENVARC:'s text at start */
    BOOL had_start;         /* ENV: had it */
    BOOL had_saved;         /* ENVARC: had it */
    char text[PV_TEXT];     /* the value now ("" = the default) */
    BOOL touched;           /* changed in the window (only those are written) */
    /* the gadget's view of text */
    LONG choice;            /* PK_CYCLE/CYCNUM/CYCSTR: the entry; PK_CHECK: 0 off, 1 on */
    LONG number;            /* PK_NUMBER, PK_CYCNUM's number */
    char str[PV_TEXT];      /* PK_CYCSTR's text */
    char otext[PV_TEXT];    /* a value no entry names, kept as found ("" = none) */
    char olabel[PV_TEXT + 20]; /* its entry's label: "<value> (set outside)" */
    LONG nchoices;          /* entries, the outside one included */
};

extern const struct PVar PV_Table[PV_COUNT];
extern struct PState PV_State[PV_COUNT];
extern char PV_Leftover[PV_LEFTOVER][PV_NAME];
extern LONG PV_Leftovers;

/* rgpvars.c: the model */
void PV_Load(void);                     /* ENV: and ENVARC: into the model, the leftovers */
void PV_FromText(LONG i, const char *t); /* a value's text into the gadget view */
void PV_ToText(LONG i);                 /* the gadget view into text */
void PV_SetChoice(LONG i, LONG c);      /* the window changed something: touched */
void PV_SetNumber(LONG i, LONG n);
void PV_SetString(LONG i, const char *s);
void PV_ResetDefaults(void);            /* Edit menu */
void PV_LastSaved(void);
void PV_Restore(void);
LONG PV_Write(BOOL save);               /* Use (FALSE) or Save (TRUE): the variables written, -1 on an error */
LONG PV_RemoveLeftovers(void);          /* deleted from ENVARC: and ENV:, -1 on an error */
LONG PV_LoadPreset(const char *path);   /* a preset into the window: the settings it named, -1 unreadable */
BOOL PV_SavePreset(const char *path);   /* the window's settings as a preset */
const char *PV_Label(LONG i, LONG c);   /* a cycle entry's label (the outside one too) */
BOOL PV_NumberOn(LONG i);               /* the number or text beside the cycle is in use */
/* a row of the window: the width it needs for a cycle entry text_w pixels
 * wide, and the cycle's width in a row row_w wide; a PK_CYCNUM row holds
 * its number gadget (num_w, gap before it) beside the cycle at every entry */
#define PV_CYCLE_ROOM 30                /* the cycle's symbol and borders */
LONG PV_RowWidth(LONG i, LONG text_w, LONG num_w, LONG gap);
LONG PV_CycleWidth(LONG i, LONG row_w, LONG num_w, LONG gap);

/* rgpdos.c (or a host test): the files */
LONG PD_Read(const char *path, char *buf, LONG max);   /* the length, -1 when there is none */
BOOL PD_Write(const char *path, const char *text);
BOOL PD_Delete(const char *path);
BOOL PD_Exists(const char *path);
/* each RadeonGL* name in dir to f (dir "ENV:" or "ENVARC:") */
void PD_Scan(const char *dir, void (*f)(const char *name));

/* small string helpers (rgpvars.c), no C library needed */
ULONG PS_Len(const char *s);
void PS_Copy(char *d, const char *s, ULONG max);
void PS_Cat(char *d, const char *s, ULONG max);
BOOL PS_Same(const char *a, const char *b);         /* ignoring case */
BOOL PS_Prefix(const char *s, const char *p);       /* ignoring case */
void PS_Num(char *d, LONG v);
LONG PS_Atol(const char *s, BOOL *ok);

/* rgpgui.c */
int PG_Main(const char *pubscreen, const char *from);

/* rgplocale.c (rgpstr.h: PS_Str and the ids) */
void PS_Open(const char *language);
void PS_Close(void);

#endif
