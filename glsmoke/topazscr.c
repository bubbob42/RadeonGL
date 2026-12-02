/*
 * topazscr.c -- TopazScr: a public screen of 640 x 256 (PAL hires) in
 * Topaz 8 for window budget tests (RadeonStat, 2026-12-02: does its window
 * fit the Amiga UI style guide's baseline?). It reports every window that
 * opens on it: size, place, and whether it fits the screen. At the end
 * (SECONDS or Ctrl-C) it sends every visitor's task a Ctrl-C and waits for
 * the windows to go. Each line is flushed at once (Run >file). Test only,
 * never shipped. C89.
 *
 *   TopazScr NAME/K,SECONDS/N,HEIGHT/N   (default TopazTest, 60 s, 256;
 *   a taller screen (interlace) shows a window's natural height)
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <graphics/text.h>
#include <graphics/modeid.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>

static const char ver[] = "$VER: TopazScr 0.1 (02.12.2026)";

struct IntuitionBase *IntuitionBase;

int main(void)
{
    static struct TextAttr topaz8 = { (STRPTR) "topaz.font", 8, FS_NORMAL, FPF_ROMFONT };
    struct RDArgs *rda;
    LONG args[3];
    STRPTR name;
    LONG secs, t, nwin, last, height;
    struct Screen *scr;
    struct Window *w;
    int rc;

    (void) ver;
    rc = 20;
    args[0] = args[1] = args[2] = 0;
    rda = ReadArgs((STRPTR) "NAME/K,SECONDS/N,HEIGHT/N", args, NULL);
    name = (rda != NULL && args[0] != 0) ? (STRPTR) args[0] : (STRPTR) "TopazTest";
    secs = (rda != NULL && args[1] != 0) ? *(LONG *) args[1] : 60;
    height = (rda != NULL && args[2] != 0) ? *(LONG *) args[2] : 256;
    if (height < 200 || height > 512)
        height = 256;
    IntuitionBase = (struct IntuitionBase *) OpenLibrary((STRPTR) "intuition.library", 39);
    if (IntuitionBase == NULL)
        goto out;
    scr = OpenScreenTags(NULL, SA_DisplayID,
                         (ULONG) (PAL_MONITOR_ID | (height > 256 ? HIRESLACE_KEY : HIRES_KEY)), SA_Width, 640,
                         SA_Height, (ULONG) height, SA_Depth, 2, SA_Font, (ULONG) &topaz8, SA_SysFont, 0,
                         SA_Title, (ULONG) "TopazTest, Topaz 8", SA_PubName, (ULONG) name,
                         SA_Type, PUBLICSCREEN, SA_ShowTitle, TRUE, TAG_DONE);
    if (scr == NULL)
    {
        PutStr("TopazScr: no screen\n");
        goto out;
    }
    PubScreenStatus(scr, 0);
    Printf("TopazScr: public screen \"%s\" %ld x %ld, font %s %ld, title bar %ld\n", (LONG) name,
           (LONG) scr->Width, (LONG) scr->Height, (LONG) scr->Font->ta_Name, (LONG) scr->Font->ta_YSize,
           (LONG) scr->BarHeight + 1);
    Flush(Output());
    last = -1;
    for (t = 0; t < secs * 2; t++)
    {
        if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
            break;
        Delay(25);
        nwin = 0;
        for (w = scr->FirstWindow; w != NULL; w = w->NextWindow)
            nwin++;
        if (nwin != last)
        {
            last = nwin;
            for (w = scr->FirstWindow; w != NULL; w = w->NextWindow)
                Printf("window \"%s\" %ld x %ld at %ld,%ld: %s\n", (LONG) (w->Title ? (char *) w->Title : ""),
                       (LONG) w->Width, (LONG) w->Height, (LONG) w->LeftEdge, (LONG) w->TopEdge,
                       (LONG) ((w->Width <= scr->Width && w->Height <= scr->Height - scr->BarHeight - 1
                                && w->LeftEdge + w->Width <= scr->Width && w->TopEdge + w->Height <= scr->Height)
                               ? "FITS" : "DOES NOT FIT"));
            Flush(Output());
        }
    }
    for (t = 0; !CloseScreen(scr); t++)
    {
        if (t % 8 == 0)
        {
            Forbid();
            for (w = scr->FirstWindow; w != NULL; w = w->NextWindow)
                if (w->UserPort != NULL && w->UserPort->mp_SigTask != NULL)
                    Signal((struct Task *) w->UserPort->mp_SigTask, SIGBREAKF_CTRL_C);
            Permit();
        }
        Delay(25);
    }
    PutStr("TopazScr: screen closed\n");
    rc = 0;
out:
    if (IntuitionBase != NULL)
        CloseLibrary((struct Library *) IntuitionBase);
    if (rda != NULL)
        FreeArgs(rda);
    return rc;
}
