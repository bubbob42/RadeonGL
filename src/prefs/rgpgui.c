/*
 * rgpgui.c -- the RadeonGL preferences editor's window (concept section 3,
 * docs/concept-prefs-2026-11.md; phase 1, 2026-12-01).
 *
 * GadTools and Intuition of V39 (AmigaOS 3.0 and later): a listview of
 * categories on the left switches the page of gadgets on the right (no
 * tabs in GadTools). Every page's gadgets are created once, in one
 * CreateContext chain after the fixed gadgets, and the chain is cut into
 * one list per page: a switch takes the shown page's list out of the window
 * (RemoveGList), clears its rectangle, adds the other (AddGList) and
 * refreshes it. The gadgets live until the window closes, so a page keeps
 * its values; before FreeGadgets the lists are linked into one chain again.
 *
 * Under the pages a box explains the setting last touched; a bubble (a
 * borderless window that is never activated) shows the same text where the
 * pointer rests (IDCMP_INTUITICKS: V40 has no bubbles of its own).
 * Save / Use / Cancel; the Edit menu's Reset to Defaults, Last Saved and
 * Restore. Built on GLBench 0.2's gui.c (the font ladder, the loop, the
 * single cleanup path).
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/lists.h>
#include <exec/nodes.h>
#include <dos/dos.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <intuition/screens.h>
#include <graphics/text.h>
#include <graphics/rastport.h>
#include <libraries/gadtools.h>
#include <libraries/asl.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include <proto/asl.h>
#include <clib/alib_protos.h>
#include <workbench/workbench.h>
#include <proto/icon.h>

#include "rgprefs.h"
#include "rglport.h"
#include "RadeonGL_rev.h"

struct Library *GadToolsBase = NULL;
struct Library *AslBase = NULL;

/* rgphelp.c */
BOOL PH_Show(struct Screen *s);
ULONG PH_Signal(void);
void PH_Handle(void);
void PH_Close(void);

/* gadget IDs */
#define GID_CATS    1
#define GID_SAVE    2
#define GID_USE     3
#define GID_CANCEL  4
#define GID_CHOOSE  5
#define GID_REMOVE  6
#define GID_MAIN    100         /* + the variable */
#define GID_EXTRA   200

#define ROWS        PV_ROWS     /* a page's rows at most */
#define BOXLINES    3           /* the explanation's lines */
#define TIPLINES    6           /* the bubble's lines at most (36 characters each; the longest help
                                 * texts, Save fast RAM's and Remove's in German, need five or six) */
#define TIPS        40

static const LONG cat_names[PAGES] = { MSG_CAT_DISPLAY, MSG_CAT_SPEED, MSG_CAT_WAITS, MSG_CAT_TESTING };

static struct Screen *scr = NULL;
static struct Screen *dri_scr = NULL;     /* the screen dri belongs to */
static struct DrawInfo *dri = NULL;
static APTR vi = NULL;
static struct TextAttr ta;
static struct TextFont *font = NULL;
static struct Window *win = NULL;
static struct Window *tipwin = NULL;
static struct Menu *menu = NULL;
static struct Gadget *glist = NULL;
static struct Gadget *fixed_tail = NULL;
static struct Gadget *page_head[PAGES];
static struct Gadget *page_tail[PAGES];
static LONG page_n[PAGES];
static LONG cur_page = 0;

static struct Gadget *g_cats = NULL;
static struct Gadget *g_main[PV_COUNT];
static struct Gadget *g_extra[PV_COUNT];
static struct Gadget *g_choose = NULL;
static struct Gadget *g_left = NULL;
static struct Gadget *g_remove = NULL;
static UBYTE gad_page[PV_COUNT];

static struct List cat_list;
static struct Node cat_node[PAGES];
static STRPTR cy_labels[PV_COUNT][PV_CHOICES + 1];
static char left_text[160];

static struct TextAttr topaz8 = { (STRPTR) "topaz.font", 8, FS_NORMAL, FPF_ROMFONT };

/* the layout, measured from the font */
static LONG fh, row, gap, mar;
static LONG lv_w, lab_w, gad_w, num_w, btn_w, cho_w, rem_w;
static LONG page_x, page_h, box_x, box_y, box_w, box_h, btn_y;
static LONG inner_w, inner_h;
static LONG box_lines = BOXLINES;

/* where the pointer may rest, and what it shows */
struct Tip
{
    WORD x, y, w, h;
    const char *text;
    BYTE page;          /* -1: every page */
};
static struct Tip tips[TIPS];
static LONG ntips;
static LONG tip_now = -1;       /* shown in the bubble */
static LONG tip_under = -1;     /* under the pointer */
static LONG tip_ticks = 0;

static const char *box_text = NULL;
static char status[200];

static struct NewMenu newmenu[] =
{
    { NM_TITLE, NULL,          NULL, 0, 0, NULL },
    { NM_ITEM,  NULL,          (STRPTR) "O", 0, 0, NULL },
    { NM_ITEM,  NULL,          (STRPTR) "A", 0, 0, NULL },
    { NM_ITEM,  NM_BARLABEL,   NULL, 0, 0, NULL },
    { NM_ITEM,  NULL,          NULL, 0, 0, NULL },
    { NM_ITEM,  NM_BARLABEL,   NULL, 0, 0, NULL },
    { NM_ITEM,  NULL,          (STRPTR) "Q", 0, 0, NULL },
    { NM_TITLE, NULL,          NULL, 0, 0, NULL },
    { NM_ITEM,  NULL,          (STRPTR) "D", 0, 0, NULL },
    { NM_ITEM,  NULL,          (STRPTR) "L", 0, 0, NULL },
    { NM_ITEM,  NULL,          (STRPTR) "R", 0, 0, NULL },
    { NM_TITLE, NULL,          NULL, 0, 0, NULL },
    { NM_ITEM,  NULL,          NULL, CHECKIT | MENUTOGGLE | CHECKED, 0, NULL },
    { NM_END,   NULL,          NULL, 0, 0, NULL }
};
/* the menus' labels, in newmenu's order (NM_BARLABEL entries skipped: -1) */
static const LONG menu_labels[] =
{
    MSG_MENU_PROJECT, MSG_MENU_OPEN, MSG_MENU_SAVEAS, -1, MSG_MENU_ABOUT, -1, MSG_MENU_QUIT,
    MSG_MENU_EDIT, MSG_MENU_RESET, MSG_MENU_LASTSAVED, MSG_MENU_RESTORE,
    MSG_MENU_SETTINGS, MSG_MENU_ICONS
};
static BOOL make_icons = TRUE;

extern struct Library *IconBase;        /* rgpmain.c */

/* --- small helpers ------------------------------------------------------------------------------ */

static LONG TextW(const char *s)
{
    struct RastPort rp;
    char t[80];
    ULONG i;
    ULONG j;

    /* without the underscore that marks a key */
    for (i = 0, j = 0; s[i] != 0 && j + 1 < sizeof(t); i++)
        if (s[i] != '_')
            t[j++] = s[i];
    t[j] = 0;
    InitRastPort(&rp);
    SetFont(&rp, font);
    return (LONG) TextLength(&rp, (STRPTR) t, (WORD) j);
}

static LONG Ask(const char *title, const char *body, const char *gads)
{
    struct EasyStruct es;

    es.es_StructSize = sizeof(es);
    es.es_Flags = 0;
    es.es_Title = (STRPTR) title;
    es.es_TextFormat = (STRPTR) "%s";           /* a % in a translation stays a % */
    es.es_GadgetFormat = (STRPTR) gads;
    return EasyRequestArgs(win, &es, NULL, (APTR) &body);
}

/* the key a label marks with an underscore, in lower case; 0 for none */
static char KeyOf(const char *label)
{
    ULONG i;
    char c;

    for (i = 0; label[i] != 0; i++)
        if (label[i] == '_' && label[i + 1] != 0)
        {
            c = label[i + 1];
            return (char) ((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
        }
    return 0;
}

static struct Window *WinOf(LONG i)
{
    return (gad_page[i] == cur_page) ? win : NULL;
}

/* --- the layout ------------------------------------------------------------------------------- */

static LONG Max(LONG a, LONG b)
{
    return (a > b) ? a : b;
}

static void Measure(void)
{
    LONG i;
    LONG c;

    fh = font->tf_YSize;
    row = fh + 6;
    gap = 4;
    mar = 6;
    lv_w = 0;
    for (i = 0; i < PAGES; i++)
        lv_w = Max(lv_w, TextW(PS_Str(cat_names[i])));
    lv_w += 26;
    lab_w = TextW(PS_Str(MSG_LBL_OTHERS));
    num_w = TextW("000000") + 12;
    gad_w = 0;
    for (i = 0; i < PV_COUNT; i++)
    {
        lab_w = Max(lab_w, TextW(PS_Str(PV_Table[i].label)));
        for (c = 0; c < PV_State[i].nchoices; c++)
            gad_w = Max(gad_w, PV_RowWidth(i, TextW(PV_Label(i, c)), num_w, gap));
    }
    lab_w += 12;
    cho_w = TextW(PS_Str(MSG_GAD_CHOOSE)) + 16;
    rem_w = TextW(PS_Str(MSG_GAD_REMOVE)) + 16;
    gad_w = Max(gad_w, num_w + gap + cho_w + 60);
    btn_w = Max(TextW(PS_Str(MSG_GAD_CANCEL)), Max(TextW(PS_Str(MSG_GAD_SAVE)), TextW(PS_Str(MSG_GAD_USE)))) + 24;
    page_x = mar + lv_w + 8;
    page_h = ROWS * row + (ROWS - 1) * gap;
    inner_w = page_x + lab_w + gad_w + mar;
    box_x = mar;
    box_y = mar + page_h + gap;
    box_w = inner_w - 2 * mar;
    box_h = box_lines * fh + 6;
    btn_y = box_y + box_h + gap;
    inner_h = btn_y + row + mar;
}

static BOOL Fits(void)
{
    return (BOOL) (inner_w + scr->WBorLeft + scr->WBorRight + 4 <= scr->Width
                   && inner_h + scr->WBorTop + scr->Font->ta_YSize + 1 + scr->WBorBottom + scr->BarHeight + 2
                      <= scr->Height);
}

/* --- the gadgets ------------------------------------------------------------------------------- */

static void AddTip(LONG x, LONG y, LONG w, LONG h, const char *text, LONG page)
{
    if (ntips >= TIPS)
        return;
    tips[ntips].x = (WORD) x;
    tips[ntips].y = (WORD) y;
    tips[ntips].w = (WORD) w;
    tips[ntips].h = (WORD) h;
    tips[ntips].text = text;
    tips[ntips].page = (BYTE) page;
    ntips++;
}

static void Labels(LONG i)
{
    LONG c;

    for (c = 0; c < PV_State[i].nchoices && c < PV_CHOICES; c++)
        cy_labels[i][c] = (STRPTR) PV_Label(i, c);
    cy_labels[i][c] = NULL;
}

static void LeftText(void)
{
    LONG i;

    left_text[0] = 0;
    if (PV_Leftovers == 0)
        PS_Copy(left_text, PS_Str(MSG_OTHERS_NONE), sizeof(left_text));
    for (i = 0; i < PV_Leftovers; i++)
    {
        if (i > 0)
            PS_Cat(left_text, ", ", sizeof(left_text));
        PS_Cat(left_text, PV_Leftover[i] + 8, sizeof(left_text));     /* without "RadeonGL" */
    }
}

/* CreateGadget with ng's position taken as inside the window's borders */
static struct Gadget *Make(ULONG kind, struct Gadget *prev, struct NewGadget *ng, LONG ox, LONG oy, ULONG tag, ...)
{
    struct Gadget *g;
    struct NewGadget n;

    n = *ng;
    n.ng_LeftEdge = (WORD) (n.ng_LeftEdge + ox);
    n.ng_TopEdge = (WORD) (n.ng_TopEdge + oy);
    g = CreateGadgetA(kind, prev, &n, (struct TagItem *) &tag);
    return g;
}

static BOOL MakeGads(void)
{
    struct NewGadget ng;
    struct Gadget *g;
    struct Gadget *prev;
    LONG ox;
    LONG oy;
    LONG p;
    LONG i;
    LONG r;
    LONG y;
    LONG x;
    LONG cw;
    const struct PVar *v;
    struct PState *st;

    ntips = 0;
    /* GadTools places gadgets from the window's corner: inside the borders
     * of a WA_InnerWidth window (as Intuition will make them) */
    ox = scr->WBorLeft;
    oy = scr->WBorTop + scr->Font->ta_YSize + 1;
    g = CreateContext(&glist);
    if (g == NULL)
        return FALSE;
    ng.ng_TextAttr = &ta;
    ng.ng_VisualInfo = vi;
    ng.ng_UserData = NULL;

    /* the fixed gadgets: the categories and the three buttons */
    ng.ng_LeftEdge = mar;
    ng.ng_TopEdge = mar;
    ng.ng_Width = lv_w;
    ng.ng_Height = page_h;
    ng.ng_GadgetText = NULL;
    ng.ng_GadgetID = GID_CATS;
    ng.ng_Flags = 0;
    g = g_cats = Make(LISTVIEW_KIND, g, &ng, ox, oy, GTLV_Labels, (ULONG) &cat_list,
                              GTLV_ShowSelected, 0, GTLV_Selected, (ULONG) cur_page, TAG_DONE);
    AddTip(mar, mar, lv_w, page_h, PS_Str(MSG_HELP_CATS), -1);
    ng.ng_TopEdge = btn_y;
    ng.ng_Height = row;
    ng.ng_Width = btn_w;
    ng.ng_Flags = PLACETEXT_IN;
    ng.ng_LeftEdge = mar;
    ng.ng_GadgetText = (STRPTR) PS_Str(MSG_GAD_SAVE);
    ng.ng_GadgetID = GID_SAVE;
    g = Make(BUTTON_KIND, g, &ng, ox, oy, GT_Underscore, '_', TAG_DONE);
    AddTip(mar, btn_y, btn_w, row, PS_Str(MSG_HELP_SAVE), -1);
    ng.ng_LeftEdge = (inner_w - btn_w) / 2;
    ng.ng_GadgetText = (STRPTR) PS_Str(MSG_GAD_USE);
    ng.ng_GadgetID = GID_USE;
    g = Make(BUTTON_KIND, g, &ng, ox, oy, GT_Underscore, '_', TAG_DONE);
    AddTip(ng.ng_LeftEdge, btn_y, btn_w, row, PS_Str(MSG_HELP_USE), -1);
    ng.ng_LeftEdge = inner_w - mar - btn_w;
    ng.ng_GadgetText = (STRPTR) PS_Str(MSG_GAD_CANCEL);
    ng.ng_GadgetID = GID_CANCEL;
    g = Make(BUTTON_KIND, g, &ng, ox, oy, GT_Underscore, '_', TAG_DONE);
    AddTip(ng.ng_LeftEdge, btn_y, btn_w, row, PS_Str(MSG_HELP_CANCEL), -1);
    if (g == NULL)
        return FALSE;
    fixed_tail = g;

    /* the pages, in one chain, cut afterwards */
    for (p = 0; p < PAGES; p++)
    {
        prev = g;
        r = 0;
        for (i = 0; i < PV_COUNT; i++)
        {
            v = &PV_Table[i];
            st = &PV_State[i];
            if (v->page != p)
                continue;
            gad_page[i] = (UBYTE) p;
            y = mar + r * (row + gap);
            x = page_x + lab_w;
            ng.ng_LeftEdge = x;
            ng.ng_TopEdge = y;
            ng.ng_Height = row;
            ng.ng_Width = gad_w;
            ng.ng_GadgetText = (STRPTR) PS_Str(v->label);
            ng.ng_GadgetID = GID_MAIN + i;
            ng.ng_Flags = PLACETEXT_LEFT;
            switch (v->kind)
            {
            case PK_CHECK:
                ng.ng_Width = (fh + 3) * 26 / 11;
                ng.ng_Height = fh + 3;
                ng.ng_TopEdge = y + (row - ng.ng_Height) / 2;
                g = g_main[i] = Make(CHECKBOX_KIND, g, &ng, ox, oy, GTCB_Checked, (ULONG) st->choice,
                                             GTCB_Scaled, TRUE, GT_Underscore, '_', TAG_DONE);
                break;
            case PK_NUMBER:
                ng.ng_Width = num_w;
                g = g_main[i] = Make(INTEGER_KIND, g, &ng, ox, oy, GTIN_Number, (ULONG) st->number,
                                             GTIN_MaxChars, 6, GT_Underscore, '_', TAG_DONE);
                break;
            default:            /* the cycles */
                Labels(i);
                cw = PV_CycleWidth(i, gad_w, num_w, gap);
                ng.ng_Width = cw;
                g = g_main[i] = Make(CYCLE_KIND, g, &ng, ox, oy, GTCY_Labels, (ULONG) cy_labels[i],
                                             GTCY_Active, (ULONG) st->choice, GT_Underscore, '_', TAG_DONE);
                if (v->kind == PK_CYCNUM)
                {
                    ng.ng_LeftEdge = x + cw + gap;
                    ng.ng_Width = num_w;
                    ng.ng_GadgetText = NULL;
                    ng.ng_GadgetID = GID_EXTRA + i;
                    g = g_extra[i] = Make(INTEGER_KIND, g, &ng, ox, oy, GTIN_Number, (ULONG) st->number,
                                                  GTIN_MaxChars, 4, GA_Disabled, (ULONG) !PV_NumberOn(i),
                                                  TAG_DONE);
                }
                else if (v->kind == PK_CYCSTR)
                {
                    /* the path and Choose... on the next row */
                    r++;
                    ng.ng_TopEdge = mar + r * (row + gap);
                    ng.ng_LeftEdge = x;
                    ng.ng_Width = gad_w - cho_w - gap;
                    ng.ng_GadgetText = NULL;
                    ng.ng_GadgetID = GID_EXTRA + i;
                    g = g_extra[i] = Make(STRING_KIND, g, &ng, ox, oy, GTST_String, (ULONG) st->str,
                                                  GTST_MaxChars, PV_TEXT - 1, GA_Disabled,
                                                  (ULONG) !PV_NumberOn(i), TAG_DONE);
                    ng.ng_LeftEdge = x + gad_w - cho_w;
                    ng.ng_Width = cho_w;
                    ng.ng_GadgetText = (STRPTR) PS_Str(MSG_GAD_CHOOSE);
                    ng.ng_GadgetID = GID_CHOOSE;
                    ng.ng_Flags = PLACETEXT_IN;
                    g = g_choose = Make(BUTTON_KIND, g, &ng, ox, oy, GT_Underscore, '_', TAG_DONE);
                    AddTip(page_x, ng.ng_TopEdge, lab_w + gad_w, row,
                           PS_Str(MSG_HELP_PATH), p);
                }
                break;
            }
            AddTip(page_x, y, lab_w + gad_w, row, PS_Str(v->help), p);
            r++;
        }
        if (p == PG_TESTING)
        {
            /* the leftover test variables and Remove */
            y = mar + r * (row + gap);
            LeftText();
            ng.ng_LeftEdge = page_x + lab_w;
            ng.ng_TopEdge = y;
            ng.ng_Width = gad_w - rem_w - gap;
            ng.ng_Height = row;
            ng.ng_GadgetText = (STRPTR) PS_Str(MSG_LBL_OTHERS);
            ng.ng_GadgetID = 0;
            ng.ng_Flags = PLACETEXT_LEFT;
            g = g_left = Make(TEXT_KIND, g, &ng, ox, oy, GTTX_Text, (ULONG) left_text, GTTX_Border, TRUE,
                                      TAG_DONE);
            ng.ng_LeftEdge = page_x + lab_w + gad_w - rem_w;
            ng.ng_Width = rem_w;
            ng.ng_GadgetText = (STRPTR) PS_Str(MSG_GAD_REMOVE);
            ng.ng_GadgetID = GID_REMOVE;
            ng.ng_Flags = PLACETEXT_IN;
            g = g_remove = Make(BUTTON_KIND, g, &ng, ox, oy, GT_Underscore, '_',
                                        GA_Disabled, (ULONG) (PV_Leftovers == 0), TAG_DONE);
            AddTip(page_x, y, lab_w + gad_w, row,
                   PS_Str(MSG_HELP_REMOVE),
                   p);
        }
        if (g == NULL)
            return FALSE;
        page_head[p] = prev->NextGadget;
        page_tail[p] = g;
    }
    /* cut: the fixed chain, then each page on its own */
    fixed_tail->NextGadget = NULL;
    for (p = 0; p < PAGES; p++)
    {
        page_tail[p]->NextGadget = NULL;
        page_n[p] = 0;
        for (g = page_head[p]; g != NULL; g = g->NextGadget)
            page_n[p]++;
    }
    return TRUE;
}

/* one chain again (FreeGadgets) */
static void Relink(void)
{
    LONG p;

    if (glist == NULL || fixed_tail == NULL)
        return;
    fixed_tail->NextGadget = page_head[0];
    for (p = 0; p < PAGES; p++)
        page_tail[p]->NextGadget = (p + 1 < PAGES) ? page_head[p + 1] : NULL;
}

/* --- the explanation and the bubble ------------------------------------------------------------- */

/* text broken at spaces into lines of at most w pixels; the lines' starts and lengths */
static LONG Wrap(struct RastPort *rp, const char *s, LONG w, const char **st, LONG *len, LONG max)
{
    LONG n;
    LONG k;
    LONG fit;
    LONG l;
    struct TextExtent te;

    n = 0;
    while (*s != 0 && n < max)
    {
        while (*s == ' ')
            s++;
        l = (LONG) PS_Len(s);
        fit = (LONG) TextFit(rp, (STRPTR) s, (UWORD) l, &te, NULL, 1, (UWORD) w, 32767);
        if (fit < l)
        {
            for (k = fit; k > 0 && s[k] != ' '; k--)
                ;
            if (k > 0)
                fit = k;
        }
        if (fit <= 0)
            break;
        st[n] = s;
        len[n] = fit;
        n++;
        s += fit;
    }
    return n;
}

static void DrawBox(void)
{
    struct RastPort *rp;
    const char *st[6];
    LONG len[6];
    LONG n;
    LONG k;
    const char *t;

    if (win == NULL)
        return;
    rp = win->RPort;
    SetAPen(rp, (ULONG) dri->dri_Pens[BACKGROUNDPEN]);
    RectFill(rp, win->BorderLeft + box_x, win->BorderTop + box_y,
             win->BorderLeft + box_x + box_w - 1, win->BorderTop + box_y + box_h - 1);
    DrawBevelBox(rp, win->BorderLeft + box_x, win->BorderTop + box_y, box_w, box_h,
                 GT_VisualInfo, (ULONG) vi, GTBB_Recessed, TRUE, TAG_DONE);
    t = (box_text != NULL) ? box_text : status;
    SetFont(rp, font);
    SetAPen(rp, (ULONG) dri->dri_Pens[TEXTPEN]);
    SetDrMd(rp, JAM1);
    n = Wrap(rp, t, box_w - 12, st, len, box_lines);
    for (k = 0; k < n; k++)
    {
        Move(rp, win->BorderLeft + box_x + 6, win->BorderTop + box_y + 3 + k * fh + font->tf_Baseline);
        Text(rp, (STRPTR) st[k], (UWORD) len[k]);
    }
}

static void Explain(const char *text)
{
    box_text = text;
    DrawBox();
}

static void TipHide(void)
{
    if (tipwin != NULL)
        CloseWindow(tipwin);
    tipwin = NULL;
    tip_now = -1;
}

static void TipShow(LONG t)
{
    struct RastPort rp0;
    struct RastPort *rp;
    const char *st[TIPLINES];
    LONG len[TIPLINES];
    LONG n;
    LONG k;
    LONG w;
    LONG h;
    LONG x;
    LONG y;
    LONG maxw;
    LONG tw;
    struct Screen *s;

    TipHide();
    s = win->WScreen;
    InitRastPort(&rp0);
    SetFont(&rp0, font);
    maxw = 36 * font->tf_XSize;
    n = Wrap(&rp0, tips[t].text, maxw, st, len, TIPLINES);
    if (n == 0)
        return;
    w = 0;
    for (k = 0; k < n; k++)
    {
        tw = (LONG) TextLength(&rp0, (STRPTR) st[k], (WORD) len[k]);
        w = Max(w, tw);
    }
    w += 10;
    h = n * fh + 6;
    /* below the item, from the pointer; above when the screen ends */
    x = win->LeftEdge + win->MouseX - 8;
    y = win->TopEdge + win->BorderTop + tips[t].y + tips[t].h + 3;
    if (y + h > s->Height - 2)
        y = win->TopEdge + win->BorderTop + tips[t].y - 3 - h;
    if (x + w > s->Width - 2)
        x = s->Width - 2 - w;
    if (x < 2)
        x = 2;
    if (y < 2)
        y = 2;
    tipwin = OpenWindowTags(NULL, WA_Left, (ULONG) x, WA_Top, (ULONG) y, WA_Width, (ULONG) w,
                            WA_Height, (ULONG) h, WA_CustomScreen, (ULONG) s, WA_Borderless, TRUE,
                            WA_Activate, FALSE, WA_RMBTrap, TRUE, WA_SmartRefresh, TRUE,
                            WA_NoCareRefresh, TRUE, WA_IDCMP, 0, TAG_DONE);
    if (tipwin == NULL)
        return;
    rp = tipwin->RPort;
    SetFont(rp, font);
    SetAPen(rp, (ULONG) dri->dri_Pens[SHINEPEN]);
    RectFill(rp, 0, 0, w - 1, h - 1);
    SetAPen(rp, (ULONG) dri->dri_Pens[SHADOWPEN]);
    Move(rp, 0, 0);
    Draw(rp, w - 1, 0);
    Draw(rp, w - 1, h - 1);
    Draw(rp, 0, h - 1);
    Draw(rp, 0, 0);
    SetAPen(rp, (ULONG) dri->dri_Pens[TEXTPEN]);
    SetDrMd(rp, JAM1);
    for (k = 0; k < n; k++)
    {
        Move(rp, 5, 3 + k * fh + font->tf_Baseline);
        Text(rp, (STRPTR) st[k], (UWORD) len[k]);
    }
    tip_now = t;
}

/* the tip under the pointer, -1 for none */
static LONG TipAt(LONG mx, LONG my)
{
    LONG t;
    LONG x;
    LONG y;

    x = mx - win->BorderLeft;
    y = my - win->BorderTop;
    for (t = 0; t < ntips; t++)
        if ((tips[t].page < 0 || tips[t].page == cur_page)
            && x >= tips[t].x && x < tips[t].x + tips[t].w && y >= tips[t].y && y < tips[t].y + tips[t].h)
            return t;
    return -1;
}

/* ten times a second while the window is active */
static void Tick(void)
{
    LONG t;

    t = TipAt(win->MouseX, win->MouseY);
    if (t != tip_under)
    {
        tip_under = t;
        tip_ticks = 0;
        if (tip_now >= 0 && t != tip_now)
            TipHide();
        return;
    }
    if (t < 0 || t == tip_now)
        return;
    tip_ticks++;
    if (tip_ticks >= 6)
        TipShow(t);
}

/* --- pages and ghosting ------------------------------------------------------------------------- */

static void ClearPage(void)
{
    struct RastPort *rp;

    rp = win->RPort;
    SetAPen(rp, (ULONG) dri->dri_Pens[BACKGROUNDPEN]);
    RectFill(rp, win->BorderLeft + page_x, win->BorderTop + mar,
             win->BorderLeft + inner_w - mar - 1, win->BorderTop + mar + page_h - 1);
}

static void ShowPage(LONG p)
{
    if (p == cur_page || p < 0 || p >= PAGES)
        return;
    TipHide();
    RemoveGList(win, page_head[cur_page], page_n[cur_page]);
    page_tail[cur_page]->NextGadget = NULL;
    ClearPage();
    cur_page = p;
    AddGList(win, page_head[p], (UWORD) ~0, page_n[p], NULL);
    RefreshGList(page_head[p], win, NULL, page_n[p]);
    GT_RefreshWindow(win, NULL);
    GT_SetGadgetAttrs(g_cats, win, NULL, GTLV_Selected, (ULONG) p, TAG_DONE);
}

static void Ghosts(void)
{
    BOOL two;
    LONG i;

    two = (BOOL) (PV_State[0].choice == 1);         /* RadeonGLBuffers: Two (copied) */
    GT_SetGadgetAttrs(g_main[1], WinOf(1), NULL, GA_Disabled, (ULONG) two, TAG_DONE);
    GT_SetGadgetAttrs(g_main[2], WinOf(2), NULL, GA_Disabled, (ULONG) two, TAG_DONE);
    for (i = 0; i < PV_COUNT; i++)
        if (g_extra[i] != NULL)
            GT_SetGadgetAttrs(g_extra[i], WinOf(i), NULL, GA_Disabled, (ULONG) !PV_NumberOn(i), TAG_DONE);
    if (g_choose != NULL)
        GT_SetGadgetAttrs(g_choose, WinOf(17), NULL, GA_Disabled, (ULONG) !PV_NumberOn(17), TAG_DONE);
}

/* the gadgets from the model (after an Edit menu item) */
static void ToGadgets(void)
{
    LONG i;
    struct Window *w;

    for (i = 0; i < PV_COUNT; i++)
    {
        w = WinOf(i);
        switch (PV_Table[i].kind)
        {
        case PK_CHECK:
            GT_SetGadgetAttrs(g_main[i], w, NULL, GTCB_Checked, (ULONG) PV_State[i].choice, TAG_DONE);
            break;
        case PK_NUMBER:
            GT_SetGadgetAttrs(g_main[i], w, NULL, GTIN_Number, (ULONG) PV_State[i].number, TAG_DONE);
            break;
        default:
            Labels(i);
            GT_SetGadgetAttrs(g_main[i], w, NULL, GTCY_Labels, (ULONG) cy_labels[i],
                              GTCY_Active, (ULONG) PV_State[i].choice, TAG_DONE);
            if (PV_Table[i].kind == PK_CYCNUM)
                GT_SetGadgetAttrs(g_extra[i], w, NULL, GTIN_Number, (ULONG) PV_State[i].number, TAG_DONE);
            else if (PV_Table[i].kind == PK_CYCSTR)
                GT_SetGadgetAttrs(g_extra[i], w, NULL, GTST_String, (ULONG) PV_State[i].str, TAG_DONE);
            break;
        }
    }
    Ghosts();
}

/* integer and string gadgets the user typed in without Return */
static void Harvest(void)
{
    LONG i;
    LONG n;
    STRPTR s;

    for (i = 0; i < PV_COUNT; i++)
    {
        if (PV_Table[i].kind == PK_NUMBER)
        {
            n = PV_State[i].number;
            GT_GetGadgetAttrs(g_main[i], WinOf(i), NULL, GTIN_Number, (ULONG) &n, TAG_DONE);
            if (n != PV_State[i].number)
                PV_SetNumber(i, n);
        }
        else if (PV_Table[i].kind == PK_CYCNUM && PV_NumberOn(i))
        {
            n = PV_State[i].number;
            GT_GetGadgetAttrs(g_extra[i], WinOf(i), NULL, GTIN_Number, (ULONG) &n, TAG_DONE);
            if (n != PV_State[i].number)
                PV_SetNumber(i, n);
        }
        else if (PV_Table[i].kind == PK_CYCSTR && PV_NumberOn(i))
        {
            s = NULL;
            GT_GetGadgetAttrs(g_extra[i], WinOf(i), NULL, GTST_String, (ULONG) &s, TAG_DONE);
            if (s != NULL && !PS_Same((const char *) s, PV_State[i].str))
                PV_SetString(i, (const char *) s);
        }
    }
}

/* --- actions ---------------------------------------------------------------------------------- */

static void Status(void)
{
    struct RglPort *p;
    ULONG n;

    n = 0;
    Forbid();
    p = (struct RglPort *) FindPort((STRPTR) RGLPORT_NAME);
    if (p != NULL && p->rp_Version >= 1)
        n = p->rp_Contexts;
    Permit();
    PS_Copy(status, PS_Str(MSG_STATUS), sizeof(status));
    if (n == 1)
        PS_Copy(status, PS_Str(MSG_STATUS_ONE), sizeof(status));
    else if (n > 1)
    {
        /* MSG_STATUS_MANY: the part before %ld, the number, the rest */
        const char *t;
        char num[12];
        ULONG k;

        t = PS_Str(MSG_STATUS_MANY);
        PS_Num(num, (LONG) n);
        for (k = 0; t[k] != 0 && !(t[k] == '%' && t[k + 1] == 'l' && t[k + 2] == 'd'); k++)
            ;
        PS_Copy(status, t, (k + 1 < sizeof(status)) ? k + 1 : sizeof(status));
        if (t[k] != 0)
        {
            PS_Cat(status, num, sizeof(status));
            PS_Cat(status, t + k + 3, sizeof(status));
        }
    }
}

static void Choose(void)
{
    struct FileRequester *fr;
    char path[PV_TEXT];
    LONG i;

    i = 17;                     /* RadeonGLLog */
    if (AslBase == NULL)
        return;
    fr = (struct FileRequester *) AllocAslRequestTags(ASL_FileRequest, ASLFR_Window, (ULONG) win,
                                                       ASLFR_TitleText, (ULONG) PS_Str(MSG_ASL_LOG),
                                                       ASLFR_DoSaveMode, TRUE,
                                                       ASLFR_InitialFile, (ULONG) "radeongl.log", TAG_DONE);
    if (fr == NULL)
        return;
    if (AslRequestTags(fr, TAG_DONE))
    {
        PS_Copy(path, (const char *) fr->fr_Drawer, sizeof(path));
        if (!AddPart((STRPTR) path, fr->fr_File, sizeof(path)))
            PS_Copy(path, (const char *) fr->fr_File, sizeof(path));
        PV_SetString(i, path);
        GT_SetGadgetAttrs(g_extra[i], WinOf(i), NULL, GTST_String, (ULONG) PV_State[i].str, TAG_DONE);
    }
    FreeAslRequest(fr);
}

static void RemoveLeft(void)
{
    char body[PV_LEFTOVER * (PV_NAME + 1) + 80];
    LONG i;

    if (PV_Leftovers == 0)
        return;
    PS_Copy(body, PS_Str(MSG_REQ_DELETE_ASK), sizeof(body));
    PS_Cat(body, "\n\n", sizeof(body));
    for (i = 0; i < PV_Leftovers; i++)
    {
        PS_Cat(body, PV_Leftover[i], sizeof(body));
        PS_Cat(body, "\n", sizeof(body));
    }
    if (Ask(PS_Str(MSG_REQ_TITLE), body, PS_Str(MSG_REQ_DELETE_GADS)) != 1)
        return;
    if (PV_RemoveLeftovers() < 0)
        Ask(PS_Str(MSG_REQ_TITLE), PS_Str(MSG_REQ_DELETE_FAIL), PS_Str(MSG_REQ_OK));
    LeftText();
    GT_SetGadgetAttrs(g_left, (cur_page == PG_TESTING) ? win : NULL, NULL, GTTX_Text, (ULONG) left_text, TAG_DONE);
    GT_SetGadgetAttrs(g_remove, (cur_page == PG_TESTING) ? win : NULL, NULL, GA_Disabled, TRUE, TAG_DONE);
}

/* FALSE: the window closes */
static BOOL DoWrite(BOOL save)
{
    Harvest();
    if (PV_Write(save) < 0)
    {
        Ask(PS_Str(MSG_REQ_TITLE), PS_Str(save ? MSG_REQ_SAVE_FAIL : MSG_REQ_USE_FAIL), PS_Str(MSG_REQ_OK));
        return TRUE;
    }
    return FALSE;
}

/* a file from the ASL requester into path; FALSE: cancelled */
static BOOL AskFile(const char *title, BOOL save, char *path, ULONG max)
{
    struct FileRequester *fr;
    BOOL ok;

    ok = FALSE;
    if (AslBase == NULL)
        return FALSE;
    fr = (struct FileRequester *) AllocAslRequestTags(ASL_FileRequest, ASLFR_Window, (ULONG) win,
                                                       ASLFR_TitleText, (ULONG) title,
                                                       ASLFR_DoSaveMode, (ULONG) save,
                                                       ASLFR_InitialDrawer, (ULONG) "SYS:Prefs/Presets",
                                                       TAG_DONE);
    if (fr == NULL)
        return FALSE;
    if (AslRequestTags(fr, TAG_DONE) && fr->fr_File[0] != 0)
    {
        PS_Copy(path, (const char *) fr->fr_Drawer, max);
        if (!AddPart((STRPTR) path, fr->fr_File, max))
            PS_Copy(path, (const char *) fr->fr_File, max);
        ok = TRUE;
    }
    FreeAslRequest(fr);
    return ok;
}

static void OpenPreset(void)
{
    char path[256];

    if (!AskFile(PS_Str(MSG_ASL_OPEN), FALSE, path, sizeof(path)))
        return;
    if (PV_LoadPreset(path) < 0)
    {
        Ask(PS_Str(MSG_REQ_TITLE), PS_Str(MSG_REQ_PRESET_READ), PS_Str(MSG_REQ_OK));
        return;
    }
    ToGadgets();
    Explain(PS_Str(MSG_PRESET_IN));
}

/* the preset, and with Create Icons? a project icon that opens it here */
static void SavePreset(void)
{
    char path[256];
    struct DiskObject *dob;

    if (!AskFile(PS_Str(MSG_ASL_SAVE), TRUE, path, sizeof(path)))
        return;
    Harvest();
    if (!PV_SavePreset(path))
    {
        Ask(PS_Str(MSG_REQ_TITLE), PS_Str(MSG_REQ_PRESET_WRITE), PS_Str(MSG_REQ_OK));
        return;
    }
    if (make_icons && IconBase != NULL)
    {
        dob = GetDefDiskObject(WBPROJECT);
        if (dob != NULL)
        {
            dob->do_DefaultTool = (STRPTR) "SYS:Prefs/RadeonGL";
            dob->do_CurrentX = NO_ICON_POSITION;
            dob->do_CurrentY = NO_ICON_POSITION;
            (void) PutDiskObject((STRPTR) path, dob);
            FreeDiskObject(dob);
        }
    }
}

static void About(void)
{
    char body[300];

    PS_Copy(body, VERS " (" DATE ")\n", sizeof(body));
    PS_Cat(body, PS_Str(MSG_REQ_ABOUT), sizeof(body));
    Ask(PS_Str(MSG_REQ_ABOUT_TITLE), body, PS_Str(MSG_REQ_OK));
}

static BOOL DoMenu(UWORD code)
{
    struct MenuItem *item;
    UWORD m;
    UWORD it;

    while (code != MENUNULL)
    {
        m = (UWORD) MENUNUM(code);
        it = (UWORD) ITEMNUM(code);
        item = ItemAddress(menu, (ULONG) code);
        if (m == 0 && it == 0)
            OpenPreset();
        else if (m == 0 && it == 1)
            SavePreset();
        else if (m == 0 && it == 3)
            About();
        else if (m == 0 && it == 5)
            return FALSE;
        else if (m == 2 && it == 0 && item != NULL)
            make_icons = (BOOL) ((item->Flags & CHECKED) != 0);
        else if (m == 1)
        {
            if (it == 0)
                PV_ResetDefaults();
            else if (it == 1)
                PV_LastSaved();
            else
                PV_Restore();
            ToGadgets();
        }
        code = (item != NULL) ? item->NextSelect : MENUNULL;
    }
    return TRUE;
}

/* a gadget's message: the model and the explanation follow */
static void GadMsg(struct Gadget *gad, UWORD code)
{
    LONG id;
    LONG i;
    LONG n;
    LONG old;
    STRPTR s;

    id = gad->GadgetID;
    if (id >= GID_EXTRA && id < GID_EXTRA + PV_COUNT)
    {
        i = id - GID_EXTRA;
        if (PV_Table[i].kind == PK_CYCNUM)
        {
            n = 0;
            GT_GetGadgetAttrs(gad, win, NULL, GTIN_Number, (ULONG) &n, TAG_DONE);
            PV_SetNumber(i, n);
            GT_SetGadgetAttrs(gad, win, NULL, GTIN_Number, (ULONG) PV_State[i].number, TAG_DONE);
        }
        else
        {
            s = NULL;
            GT_GetGadgetAttrs(gad, win, NULL, GTST_String, (ULONG) &s, TAG_DONE);
            if (s != NULL)
                PV_SetString(i, (const char *) s);
        }
        Explain(PS_Str(PV_Table[i].help));
        return;
    }
    if (id < GID_MAIN || id >= GID_MAIN + PV_COUNT)
        return;
    i = id - GID_MAIN;
    switch (PV_Table[i].kind)
    {
    case PK_CHECK:
        PV_SetChoice(i, (gad->Flags & GFLG_SELECTED) ? 1 : 0);
        break;
    case PK_NUMBER:
        n = 0;
        GT_GetGadgetAttrs(gad, win, NULL, GTIN_Number, (ULONG) &n, TAG_DONE);
        PV_SetNumber(i, n);
        GT_SetGadgetAttrs(gad, win, NULL, GTIN_Number, (ULONG) PV_State[i].number, TAG_DONE);
        break;
    default:
        old = PV_State[i].choice;
        /* MOVE16 on: a warning first (a board that cannot burst may hang) */
        if (i == 19 && old == 0 && code != 0
            && Ask(PS_Str(MSG_REQ_TITLE), PS_Str(MSG_REQ_MOVE16), PS_Str(MSG_REQ_MOVE16_GADS)) != 1)
        {
            GT_SetGadgetAttrs(gad, win, NULL, GTCY_Active, 0, TAG_DONE);
            break;
        }
        PV_SetChoice(i, (LONG) code);
        break;
    }
    Ghosts();
    Explain(PS_Str(PV_Table[i].help));
}

/* a key: the buttons, the categories, or the gadget whose label marks it */
static LONG Key(UWORD code, BOOL *run)
{
    char c;
    BOOL back;
    LONG i;
    LONG n;

    c = (char) code;
    back = (BOOL) (c >= 'A' && c <= 'Z');
    if (back)
        c = (char) (c - 'A' + 'a');
    if (code == 27 || c == KeyOf(PS_Str(MSG_GAD_CANCEL)))
    {
        *run = FALSE;
        return 0;
    }
    if (c == KeyOf(PS_Str(MSG_GAD_SAVE)) || c == KeyOf(PS_Str(MSG_GAD_USE)))
    {
        *run = DoWrite((BOOL) (c == KeyOf(PS_Str(MSG_GAD_SAVE))));
        return 0;
    }
    if (cur_page == PG_TESTING && c == KeyOf(PS_Str(MSG_GAD_CHOOSE)) && PV_NumberOn(17))
    {
        Choose();
        return 0;
    }
    if (cur_page == PG_TESTING && c == KeyOf(PS_Str(MSG_GAD_REMOVE)))
    {
        RemoveLeft();
        return 0;
    }
    for (i = 0; i < PV_COUNT; i++)
    {
        if (gad_page[i] != cur_page || KeyOf(PS_Str(PV_Table[i].label)) != c)
            continue;
        if (g_main[i]->Flags & GFLG_DISABLED)
            return 0;
        switch (PV_Table[i].kind)
        {
        case PK_CHECK:
            PV_SetChoice(i, PV_State[i].choice ? 0 : 1);
            GT_SetGadgetAttrs(g_main[i], win, NULL, GTCB_Checked, (ULONG) PV_State[i].choice, TAG_DONE);
            break;
        case PK_NUMBER:
            ActivateGadget(g_main[i], win, NULL);
            break;
        default:
            n = PV_State[i].nchoices;
            GadMsg(g_main[i], (UWORD) ((PV_State[i].choice + (back ? n - 1 : 1)) % n));
            GT_SetGadgetAttrs(g_main[i], win, NULL, GTCY_Active, (ULONG) PV_State[i].choice, TAG_DONE);
            return 0;
        }
        Ghosts();
        Explain(PS_Str(PV_Table[i].help));
        return 0;
    }
    return 0;
}

/* --- the window --------------------------------------------------------------------------------- */

int PG_Main(const char *pubscreen, const char *from)
{
    struct IntuiMessage *im;
    ULONG cls;
    UWORD code;
    struct Gadget *gad;
    BOOL run;
    int rc;
    LONG p;
    ULONG sigs;

    rc = RETURN_FAIL;
    for (p = 0; p < PAGES; p++)
    {
        page_head[p] = NULL;
        page_tail[p] = NULL;
    }
    for (p = 0; p < PV_COUNT; p++)
    {
        g_main[p] = NULL;
        g_extra[p] = NULL;
    }
    NewList(&cat_list);
    for (p = 0; p < PAGES; p++)
    {
        cat_node[p].ln_Name = (char *) PS_Str(cat_names[p]);
        cat_node[p].ln_Type = 0;
        cat_node[p].ln_Pri = 0;
        AddTail(&cat_list, &cat_node[p]);
    }
    GadToolsBase = OpenLibrary((STRPTR) "gadtools.library", 39);
    AslBase = OpenLibrary((STRPTR) "asl.library", 38);
    if (GadToolsBase == NULL)
    {
        PutStr("RadeonGL: gadtools.library 39 (AmigaOS 3.0 or later) did not open\n");
        goto out;
    }
    PV_Load();
    if (from != NULL && PV_LoadPreset(from) < 0)
        Printf("RadeonGL: the preset %s could not be read\n", (LONG) from);
    Status();
    scr = LockPubScreen((STRPTR) pubscreen);
    if (scr == NULL)
        scr = LockPubScreen(NULL);
    if (scr == NULL)
        goto out;
    vi = GetVisualInfo(scr, TAG_DONE);
    dri = GetScreenDrawInfo(scr);
    dri_scr = scr;
    if (vi == NULL || dri == NULL)
        goto out;
    /* the screen's font; topaz 8 when the window does not fit; then a one-line box */
    ta = *scr->Font;
    font = OpenFont(&ta);
    if (font != NULL)
    {
        Measure();
        if (!Fits())
        {
            CloseFont(font);
            font = NULL;
        }
    }
    if (font == NULL)
    {
        ta = topaz8;
        font = OpenFont(&ta);
        if (font == NULL)
            goto out;
        Measure();
        if (!Fits())
        {
            box_lines = 1;
            Measure();
        }
    }
    if (!MakeGads())
    {
        PutStr("RadeonGL: the gadgets could not be made\n");
        goto out;
    }
    for (p = 0; p < (LONG) (sizeof(menu_labels) / sizeof(menu_labels[0])); p++)
        if (menu_labels[p] >= 0)
            newmenu[p].nm_Label = (STRPTR) PS_Str(menu_labels[p]);
    menu = CreateMenus(newmenu, TAG_DONE);
    if (menu != NULL && !LayoutMenus(menu, vi, GTMN_NewLookMenus, TRUE, TAG_DONE))
    {
        FreeMenus(menu);
        menu = NULL;
    }
    win = OpenWindowTags(NULL,
                         WA_Left, 40, WA_Top, (ULONG) (scr->BarHeight + 8),
                         WA_InnerWidth, (ULONG) inner_w, WA_InnerHeight, (ULONG) inner_h,
                         WA_Title, (ULONG) PS_Str(MSG_WIN_TITLE), WA_ScreenTitle, (ULONG) VERS,
                         WA_PubScreen, (ULONG) scr, WA_Gadgets, (ULONG) glist,
                         WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_REFRESHWINDOW | IDCMP_MENUPICK | IDCMP_VANILLAKEY
                             | IDCMP_RAWKEY | IDCMP_INTUITICKS | IDCMP_MOUSEBUTTONS | IDCMP_INACTIVEWINDOW
                             | BUTTONIDCMP | CYCLEIDCMP | CHECKBOXIDCMP | INTEGERIDCMP | LISTVIEWIDCMP,
                         WA_Flags, WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET | WFLG_ACTIVATE
                             | WFLG_SMART_REFRESH,
                         WA_NewLookMenus, TRUE, WA_AutoAdjust, TRUE,
                         TAG_DONE);
    if (win == NULL)
        goto out;
    UnlockPubScreen(NULL, scr);
    scr = NULL;
    AddGList(win, page_head[cur_page], (UWORD) ~0, page_n[cur_page], NULL);
    RefreshGList(page_head[cur_page], win, NULL, page_n[cur_page]);
    GT_RefreshWindow(win, NULL);
    if (menu != NULL)
        SetMenuStrip(win, menu);
    Ghosts();
    DrawBox();

    run = TRUE;
    while (run)
    {
        sigs = Wait((1UL << win->UserPort->mp_SigBit) | PH_Signal() | SIGBREAKF_CTRL_C);
        if (sigs & SIGBREAKF_CTRL_C)    /* Break: as Cancel, nothing written */
            run = FALSE;
        if (sigs & PH_Signal())
            PH_Handle();
        while (run && (im = GT_GetIMsg(win->UserPort)) != NULL)
        {
            cls = im->Class;
            code = im->Code;
            gad = (struct Gadget *) im->IAddress;
            GT_ReplyIMsg(im);
            if (cls != IDCMP_INTUITICKS && cls != IDCMP_REFRESHWINDOW)
                TipHide();
            switch (cls)
            {
            case IDCMP_CLOSEWINDOW:
                run = FALSE;
                break;
            case IDCMP_REFRESHWINDOW:
                GT_BeginRefresh(win);
                DrawBox();
                GT_EndRefresh(win, TRUE);
                break;
            case IDCMP_INTUITICKS:
                Tick();
                break;
            case IDCMP_MENUPICK:
                run = DoMenu(code);
                break;
            case IDCMP_VANILLAKEY:
                (void) Key(code, &run);
                break;
            case IDCMP_RAWKEY:
                if (code == 0x5F && !PH_Show(win->WScreen))      /* Help */
                    Explain(PS_Str(MSG_NO_HELP));
                else if (code == 0x4C && cur_page > 0)          /* cursor up */
                    ShowPage(cur_page - 1);
                else if (code == 0x4D && cur_page + 1 < PAGES)  /* cursor down */
                    ShowPage(cur_page + 1);
                break;
            case IDCMP_GADGETUP:
                switch (gad->GadgetID)
                {
                case GID_CATS:
                    ShowPage((LONG) code);
                    break;
                case GID_SAVE:
                    run = DoWrite(TRUE);
                    break;
                case GID_USE:
                    run = DoWrite(FALSE);
                    break;
                case GID_CANCEL:
                    run = FALSE;
                    break;
                case GID_CHOOSE:
                    Choose();
                    break;
                case GID_REMOVE:
                    RemoveLeft();
                    break;
                default:
                    GadMsg(gad, code);
                    break;
                }
                break;
            default:
                break;
            }
        }
    }
    rc = RETURN_OK;

out:
    TipHide();
    PH_Close();                 /* its windows before the screen may go */
    if (dri != NULL)            /* while the window still holds the screen */
        FreeScreenDrawInfo(dri_scr, dri);
    dri = NULL;
    if (win != NULL)
    {
        if (menu != NULL)
            ClearMenuStrip(win);
        CloseWindow(win);
    }
    win = NULL;
    Relink();
    if (glist != NULL)
        FreeGadgets(glist);
    glist = NULL;
    if (menu != NULL)
        FreeMenus(menu);
    menu = NULL;
    if (font != NULL)
        CloseFont(font);
    font = NULL;
    if (vi != NULL)
        FreeVisualInfo(vi);
    vi = NULL;
    if (scr != NULL)
        UnlockPubScreen(NULL, scr);
    scr = NULL;
    if (AslBase != NULL)
        CloseLibrary(AslBase);
    AslBase = NULL;
    if (GadToolsBase != NULL)
        CloseLibrary(GadToolsBase);
    GadToolsBase = NULL;
    return rc;
}
