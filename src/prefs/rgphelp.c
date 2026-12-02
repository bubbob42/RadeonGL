/*
 * rgphelp.c -- the Help key: RadeonGL.guide's Settings node, asynchronous
 * (amigaguide.library 39, optional). Phase 2 (2026-12-01).
 *
 * The guide is looked for in PROGDIR: (the copy in the RadeonGL drawer),
 * then where the editor's GUIDE Tool Type says (the Installer sets it on
 * SYS:Prefs/RadeonGL), then HELP:. Opened at the first Help; a fresh client
 * drops commands until it is up, so the first LINK waits for its
 * ActiveToolID/ToolStatusID message (memory amigaguide-async-help);
 * WINDOWTOFRONT goes before every LINK, or a guide behind the editor
 * changes its page unseen. CloseAmigaGuide before the editor's screen goes.
 */

#include <exec/types.h>
#include <exec/libraries.h>
#include <dos/dos.h>
#include <libraries/amigaguide.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/amigaguide.h>

#include "rgprefs.h"

struct Library *AmigaGuideBase = NULL;

static struct NewAmigaGuide nag;        /* valid until the client answers: not on the stack */
static AMIGAGUIDECONTEXT agc = NULL;
static char guide[256];
static char tooltype_guide[256];
static BOOL ready = FALSE;
static BOOL pending = FALSE;

void PH_SetGuide(const char *path)
{
    PS_Copy(tooltype_guide, path, sizeof(tooltype_guide));
}

static BOOL Exists(const char *path)
{
    BPTR l;

    l = Lock((STRPTR) path, ACCESS_READ);
    if (l == 0)
        return FALSE;
    UnLock(l);
    return TRUE;
}

static BOOL Find(void)
{
    if (Exists("PROGDIR:RadeonGL.guide"))
        PS_Copy(guide, "PROGDIR:RadeonGL.guide", sizeof(guide));
    else if (tooltype_guide[0] != 0 && Exists(tooltype_guide))
        PS_Copy(guide, tooltype_guide, sizeof(guide));
    else if (Exists("HELP:RadeonGL.guide"))
        PS_Copy(guide, "HELP:RadeonGL.guide", sizeof(guide));
    else
        return FALSE;
    return TRUE;
}

static void Link(void)
{
    SendAmigaGuideCmd(agc, (STRPTR) "WINDOWTOFRONT", TAG_DONE);
    SendAmigaGuideCmd(agc, (STRPTR) "LINK Settings", TAG_DONE);
}

/* FALSE: no help (no library, no guide) */
BOOL PH_Show(struct Screen *s)
{
    if (agc != NULL)
    {
        if (ready)
            Link();
        else
            pending = TRUE;
        return TRUE;
    }
    if (AmigaGuideBase == NULL)
        AmigaGuideBase = OpenLibrary((STRPTR) "amigaguide.library", 39);
    if (AmigaGuideBase == NULL || !Find())
        return FALSE;
    nag.nag_Lock = 0;
    nag.nag_Name = (STRPTR) guide;
    nag.nag_Screen = s;
    nag.nag_PubScreen = NULL;
    nag.nag_HostPort = NULL;
    nag.nag_ClientPort = NULL;
    nag.nag_BaseName = (STRPTR) "RadeonGLPrefs";
    nag.nag_Flags = 0;
    nag.nag_Context = NULL;
    nag.nag_Node = (STRPTR) "Settings";     /* (an asynchronous open ignores it: the LINK follows) */
    nag.nag_Line = 0;
    nag.nag_Extens = NULL;
    nag.nag_Client = NULL;
    agc = OpenAmigaGuideAsync(&nag, TAG_DONE);
    if (agc == NULL)
        return FALSE;
    ready = FALSE;
    pending = TRUE;
    return TRUE;
}

ULONG PH_Signal(void)
{
    return (agc != NULL) ? AmigaGuideSignal(agc) : 0;
}

void PH_Handle(void)
{
    struct AmigaGuideMsg *m;

    if (agc == NULL)
        return;
    while ((m = GetAmigaGuideMsg(agc)) != NULL)
    {
        if (m->agm_Type == ActiveToolID || m->agm_Type == ToolStatusID)
            ready = TRUE;
        ReplyAmigaGuideMsg(m);
    }
    if (ready && pending)
    {
        pending = FALSE;
        Link();
    }
}

void PH_Close(void)
{
    if (agc != NULL)
        CloseAmigaGuide(agc);
    agc = NULL;
    ready = FALSE;
    pending = FALSE;
    if (AmigaGuideBase != NULL)
        CloseLibrary(AmigaGuideBase);
    AmigaGuideBase = NULL;
}
