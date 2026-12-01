/*
 * rgpmain.c -- RadeonGL's preferences editor, SYS:Prefs/RadeonGL: the
 * start (a Shell's arguments, or Workbench), then the window (rgpgui.c).
 * Phase 1 (2026-12-01): PUBSCREEN; FROM/USE/SAVE presets come in phase 2
 * (docs/concept-prefs-2026-11.md section 5).
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "rgprefs.h"
#include "RadeonGL_rev.h"

/* not static: SAS/C drops an unreferenced static, and Version finds nothing */
const char rgp_ver[] = VERSTAG " preferences editor";

#define TEMPLATE "PUBSCREEN/K"

int main(int argc, char **argv)
{
    struct RDArgs *rda;
    LONG args[1];
    char screen[64];
    int rc;

    (void) argv;
    screen[0] = 0;
    if (argc > 0)
    {
        args[0] = 0;
        rda = ReadArgs((STRPTR) TEMPLATE, args, NULL);
        if (rda == NULL)
        {
            PrintFault(IoErr(), (STRPTR) "RadeonGL");
            return RETURN_FAIL;
        }
        if (args[0] != 0)
            PS_Copy(screen, (const char *) args[0], sizeof(screen));
        FreeArgs(rda);
    }
    rc = PG_Main(screen[0] ? screen : NULL);
    return rc;
}
