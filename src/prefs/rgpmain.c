/*
 * rgpmain.c -- RadeonGL's preferences editor, SYS:Prefs/RadeonGL: the
 * start, then the window (rgpgui.c). As 3.x preferences editors:
 *
 *   RadeonGL [FROM <preset>] [EDIT] [USE] [SAVE] [PUBSCREEN <name>] [LANGUAGE <name>]
 *
 * FROM loads a preset (RadeonGLxxx=value lines) into the window; with USE
 * or SAVE it is applied without one (for scripts and a tester's
 * instructions: "RadeonGL FROM RAM:fast.prefs USE"; rc 0, or 10 with a
 * message). From Workbench: a preset's project icon whose Default Tool is
 * the editor opens it in the window; Tool Types PUBSCREEN, and GUIDE (where
 * RadeonGL.guide is: the Installer sets it).
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <workbench/workbench.h>
#include <workbench/startup.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/icon.h>

#include "rgprefs.h"
#include "RadeonGL_rev.h"

/* not static: SAS/C drops an unreferenced static, and Version finds nothing */
const char rgp_ver[] = VERSTAG " preferences editor";

#define TEMPLATE "FROM,EDIT/S,USE/S,SAVE/S,PUBSCREEN/K,LANGUAGE/K"
#define A_FROM   0
#define A_EDIT   1
#define A_USE    2
#define A_SAVE   3
#define A_SCREEN 4
#define A_LANG   5

struct Library *IconBase = NULL;

void PH_SetGuide(const char *path);     /* rgphelp.c */

/* Workbench: the icon's Tool Types; a preset given as the second argument */
static void WbStart(struct WBStartup *wb, char *screen, ULONG smax, char *from, ULONG fmax)
{
    struct DiskObject *dob;
    BPTR old;
    STRPTR v;

    if (wb == NULL || wb->sm_NumArgs < 1 || IconBase == NULL)
        return;
    old = CurrentDir(wb->sm_ArgList[0].wa_Lock);
    dob = GetDiskObject(wb->sm_ArgList[0].wa_Name);
    if (dob != NULL)
    {
        /* do_ToolTypes is STRPTR *, FindToolType takes CONST_STRPTR *: C does
         * not convert those by itself (the NDK's declarations, not a mismatch) */
        v = FindToolType((CONST_STRPTR *) dob->do_ToolTypes, (STRPTR) "PUBSCREEN");
        if (v != NULL)
            PS_Copy(screen, (const char *) v, smax);
        v = FindToolType((CONST_STRPTR *) dob->do_ToolTypes, (STRPTR) "GUIDE");
        if (v != NULL)
            PH_SetGuide((const char *) v);
        FreeDiskObject(dob);
    }
    CurrentDir(old);
    /* a preset's icon double-clicked: its file */
    if (wb->sm_NumArgs >= 2 && wb->sm_ArgList[1].wa_Lock != 0
        && NameFromLock(wb->sm_ArgList[1].wa_Lock, (STRPTR) from, (LONG) fmax)
        && !AddPart((STRPTR) from, wb->sm_ArgList[1].wa_Name, fmax))
        from[0] = 0;
}

/* FROM with USE or SAVE: no window */
static int Apply(const char *from, BOOL save)
{
    LONG n;

    PV_Load();
    n = PV_LoadPreset(from);
    if (n < 0)
    {
        Printf("RadeonGL: the preset %s could not be read\n", (LONG) from);
        return RETURN_ERROR;
    }
    if (PV_Write(save) < 0)
    {
        PutStr(save ? "RadeonGL: the settings could not be saved\n"
                    : "RadeonGL: the settings could not be written to ENV:\n");
        return RETURN_ERROR;
    }
    return RETURN_OK;
}

int main(int argc, char **argv)
{
    struct RDArgs *rda;
    LONG args[6];
    char screen[64];
    char from[256];
    int rc;
    LONG i;

    screen[0] = 0;
    from[0] = 0;
    rc = RETURN_FAIL;
    IconBase = OpenLibrary((STRPTR) "icon.library", 36);       /* optional: Tool Types, preset icons */
    if (argc == 0)
    {
        PS_Open(NULL);
        WbStart((struct WBStartup *) argv, screen, sizeof(screen), from, sizeof(from));
        rc = PG_Main(screen[0] ? screen : NULL, from[0] ? from : NULL);
        goto out;
    }
    for (i = 0; i < 6; i++)
        args[i] = 0;
    rda = ReadArgs((STRPTR) TEMPLATE, args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "RadeonGL");
        goto out;
    }
    if (args[A_FROM] != 0)
        PS_Copy(from, (const char *) args[A_FROM], sizeof(from));
    if (args[A_SCREEN] != 0)
        PS_Copy(screen, (const char *) args[A_SCREEN], sizeof(screen));
    PS_Open((const char *) args[A_LANG]);       /* (before FreeArgs: the name lives in rda) */
    FreeArgs(rda);
    if ((args[A_USE] || args[A_SAVE]) && !args[A_EDIT])
    {
        if (from[0] == 0)
        {
            PutStr("RadeonGL: USE and SAVE need a preset (FROM)\n");
            rc = RETURN_ERROR;
            goto out;
        }
        rc = Apply(from, (BOOL) (args[A_SAVE] != 0));
        goto out;
    }
    rc = PG_Main(screen[0] ? screen : NULL, from[0] ? from : NULL);

out:
    PS_Close();
    if (IconBase != NULL)
        CloseLibrary(IconBase);
    IconBase = NULL;
    return rc;
}
