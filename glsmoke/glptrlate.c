/*
 * glptrlate.c -- GLPtrLate: is MGLSetPointer's empty sprite freed while
 * Intuition still writes the pointer's position into it? (2026-12-23)
 *
 *   GLPtrLate [ROUNDS]          default 30, about 30 s
 *
 * A GL window, mglSetPointer, another window takes the activation, then
 *   part 1  mglClearPointer                               ROUNDS times
 *   part 2  the context deleted                           ROUNDS / 5
 *   part 3  the context deleted, the library flushed out  ROUNDS / 5
 *   part 4  as part 1 without the other window            the control
 * Right after each, before any other task runs, the test claims the image's
 * 8 bytes with AllocAbs: that works only when the library has freed them.
 * They are marked and watched for WATCH frames while the mouse moves: a
 * marker that changes is a write into memory the library had given back.
 * INVALID unless the position was seen in the image while it was in use and
 * the other window became the active one.
 *
 * rc 0 clean, 20 written after the free, 10 invalid or no setup.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <stdlib.h>
#include <string.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/minigl.h>

static const char ver[] = "$VER: GLPtrLate 0.1 (23.12.2026)";

#define MARK  0xDEADBEEFUL
#define WATCH 25

extern struct IntuitionBase *IntuitionBase;
static struct IOStdReq *in;
static LONG live, lost, tried, freed, late, last;

static void MoveMouse(WORD dx, WORD dy)
{
    struct InputEvent ie;

    memset(&ie, 0, sizeof(ie));
    ie.ie_Class = IECLASS_RAWMOUSE;
    ie.ie_Code = IECODE_NOBUTTON;
    ie.ie_Qualifier = IEQUALIFIER_RELATIVEMOUSE;
    ie.ie_X = dx;
    ie.ie_Y = dy;
    in->io_Command = IND_WRITEEVENT;
    in->io_Data = (APTR) &ie;
    in->io_Length = sizeof(ie);
    in->io_Flags = 0;
    DoIO((struct IORequest *) in);
}

/* a GL window of the Workbench, its pointer the empty sprite, the mouse moved */
static struct Window *Begin(int make)
{
    struct Window *w;
    ULONG *img;
    int i;

    if (make)
    {
        mglChooseWindowMode(GL_TRUE);
        if (!mglCreateContext(50, 50, 160, 120))
            return NULL;
    }
    w = (struct Window *) mglGetWindowHandle();
    if (w == NULL)
        return NULL;
    ActivateWindow(w);
    Delay(3);
    mglSetPointer();
    img = (ULONG *) w->Pointer;
    for (i = 0; i < 3; i++)
    {
        MoveMouse(2, 1);
        WaitTOF();
    }
    if (img != NULL && *img != 0)
        live++;
    return w;
}

static void Other(struct Window *o)
{
    int i;

    ActivateWindow(o);
    for (i = 0; i < 10 && IntuitionBase->ActiveWindow != o; i++)
        WaitTOF();
    if (IntuitionBase->ActiveWindow == o)
        lost++;
}

/* under Forbid, right after the call that may have freed it */
static ULONG *Claim(ULONG *img)
{
    ULONG *b;

    b = (ULONG *) AllocAbs(8, img);
    if (b != NULL)
        b[0] = b[1] = MARK;
    return b;
}

static void Watch(volatile ULONG *b)
{
    int f, hit;

    tried++;
    hit = 0;
    for (f = 0; f < WATCH; f++)
    {
        MoveMouse((f & 1) ? 3 : -3, (f & 1) ? 1 : -1);
        WaitTOF();
        if (b != NULL && (b[0] != MARK || b[1] != MARK))
        {
            hit = 1;
            if (f + 1 > last)
                last = f + 1;
            b[0] = b[1] = MARK;
        }
    }
    late += hit;
    if (b != NULL)
    {
        freed++;
        FreeMem((APTR) b, 8);
    }
}

static LONG Say(const char *what)
{
    LONG l;

    l = late;
    Printf("GLPtrLate %s: %ld rounds, the image freed in %ld, written after that in %ld (last in frame %ld)\n",
           (LONG) what, tried, freed, late, last);
    tried = freed = late = last = 0;
    return l;
}

int main(int argc, char **argv)
{
    struct MsgPort *port;
    struct Window *o, *w;
    ULONG *img, *b;
    LONG rounds, r, bad, valid, want;
    int opened, part, rc;
    APTR p;

    rounds = (argc > 1) ? atol(argv[1]) : 30;
    if (rounds < 10)
        rounds = 10;
    bad = 0;
    want = 0;
    valid = 1;
    opened = 0;
    rc = 10;
    (void) ver;
    o = NULL;
    port = CreateMsgPort();
    in = port ? (struct IOStdReq *) CreateIORequest(port, sizeof(struct IOStdReq)) : NULL;
    if (in != NULL && OpenDevice("input.device", 0, (struct IORequest *) in, 0) == 0)
        opened = 1;
    if (opened)
        o = OpenWindowTags(NULL, WA_Left, 300, WA_Top, 50, WA_Width, 100, WA_Height, 50,
                           WA_Title, (ULONG) "GLPtrLate", WA_Activate, FALSE, TAG_DONE);
    if (o == NULL)
        goto out;
    /* parts 1 and 4: one context, the pointer to and fro */
    if (!MiniGLOpen())
        goto out;
    for (part = 0; part < 2; part++)
    {
        for (r = 0; r < rounds; r++)
        {
            w = Begin(part == 0 && r == 0);
            if (w == NULL)
            {
                PutStr("GLPtrLate: no GL window\n");
                MiniGLClose();
                goto out;
            }
            img = (ULONG *) w->Pointer;
            if (part == 0)
            {
                Other(o);
                want++;
            }
            Forbid();
            mglClearPointer();
            b = Claim(img);
            Permit();
            Watch(b);
        }
        bad += Say(part == 0 ? "mglClearPointer" : "control, the window stays active");
    }
    mglDeleteContext();
    MiniGLClose();
    /* parts 2 and 3 */
    for (part = 0; part < 2; part++)
    {
        for (r = 0; r < rounds / 5; r++)
        {
            if (!MiniGLOpen())
                goto out;
            w = Begin(1);
            if (w == NULL)
            {
                MiniGLClose();
                goto out;
            }
            img = (ULONG *) w->Pointer;
            Other(o);
            want++;
            Forbid();
            mglDeleteContext();
            b = (part == 0) ? Claim(img) : NULL;
            if (part == 1)
            {
                MiniGLClose();
                p = AllocMem(0x7ffffff0UL, MEMF_PUBLIC);     /* flushes the libraries */
                if (p != NULL)
                    FreeMem(p, 0x7ffffff0UL);
                b = Claim(img);
            }
            Permit();
            Watch(b);
            if (part == 0)
                MiniGLClose();
        }
        bad += Say(part == 0 ? "context deleted" : "library flushed");
    }
    if (live < want / 2 || lost < want / 2)
        valid = 0;
    Printf("GLPtrLate: position seen in the live image %ld times, activation lost %ld of %ld\n", live, lost, want);
    rc = bad ? 20 : valid ? 0 : 10;
    Printf("GLPtrLate: %s\n", (LONG) (bad ? "FAIL, written after the free" : valid ? "PASS" : "INVALID"));
out:
    if (o != NULL)
        CloseWindow(o);
    if (opened)
        CloseDevice((struct IORequest *) in);
    if (in != NULL)
        DeleteIORequest((struct IORequest *) in);
    if (port != NULL)
        DeleteMsgPort(port);
    return rc;
}
