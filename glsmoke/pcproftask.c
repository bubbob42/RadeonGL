/*
 * pcproftask.c -- PC samples of another program, for programs without a
 * profiler of their own (GLBench, run with NOFORBID).
 *
 *   PCProfTask NAME/A,FILE/A,DELAY/N,SECS/N,INTERVAL/N,LONGS/N,WAITMAX/N
 *
 * Waits (up to WAITMAX seconds, default 120) until a CLI process runs a
 * command whose name is NAME or ends in /NAME or :NAME, waits DELAY more
 * seconds (default 10), then samples it for SECS seconds (default 20)
 * every INTERVAL microseconds (default 4000), as pcprof.c samples its own
 * program: under Disable(), the target's state and LONGS (default 64)
 * longwords at its saved stack pointer. Sampling stops early when the
 * command ends.
 *
 * The file has pcprof.c's layout -- 'PROF', the address minigl.library's
 * vector -30 jumps to (LibGetDispatchTable), the address of the command's
 * first hunk, the sample count, the samples -- so tools/profile.py's
 * functions read it; the command's hunks are printed for the host side.
 * Between samples the sampler sleeps on timer.device at the target's
 * priority + 20, as pcprof.c's sampler does.
 *
 * Built by hand (no Makefile rule):
 *   m68k-amigaos-gcc -std=gnu99 -noixemul -m68060 -O2 -Wall -Wextra
 *       -Wno-pointer-sign -o dist/GLSmoke/PCProfTask glsmoke/pcproftask.c -lamiga
 * Run beside the program (docs/hw/a4000d/glbench_run.py GLB_PROF does it
 * for GLBench) with stdout redirected inside the Run: "Run >NIL: PCProfTask
 * >file ..." -- "Run >file" sends only Run's own line there.
 */

#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <exec/libraries.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>

extern struct ExecBase *SysBase;

static int Lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

/* bstr: a BCPL string; TRUE if it is name, or ends in /name or :name */
static BOOL TailIs(const UBYTE *bstr, const char *name)
{
    ULONG len;
    ULONG n;
    ULONG k;
    UBYTE c;

    len = bstr[0];
    n = 0;
    while (name[n] != 0)
        n++;
    if (len < n)
        return FALSE;
    for (k = 0; k < n; k++)
        if (Lower(bstr[1 + len - n + k]) != Lower((UBYTE) name[k]))
            return FALSE;
    if (len > n)
    {
        c = bstr[len - n];
        if (c != '/' && c != ':')
            return FALSE;
    }
    return TRUE;
}

/* called under Disable() */
static struct Process *FindCmd(struct List *l, const char *name)
{
    struct Node *nd;
    struct Process *pr;
    struct CommandLineInterface *cli;

    for (nd = l->lh_Head; nd->ln_Succ != NULL; nd = nd->ln_Succ)
    {
        if (nd->ln_Type != NT_PROCESS)
            continue;
        pr = (struct Process *) nd;
        if (pr->pr_CLI == 0)
            continue;
        cli = (struct CommandLineInterface *) BADDR(pr->pr_CLI);
        if (cli->cli_Module == 0 || cli->cli_CommandName == 0)
            continue;
        if (TailIs((const UBYTE *) BADDR(cli->cli_CommandName), name))
            return pr;
    }
    return NULL;
}

/* called under Disable() */
static BOOL InList(struct List *l, struct Task *t)
{
    struct Node *nd;

    for (nd = l->lh_Head; nd->ln_Succ != NULL; nd = nd->ln_Succ)
        if (nd == &t->tc_Node)
            return TRUE;
    return FALSE;
}

/* called under Forbid() */
static ULONG LibAnchor(void)
{
    struct Library *lib;
    UWORD *v;

    lib = (struct Library *) FindName(&SysBase->LibList, (STRPTR) "minigl.library");
    if (lib == NULL)
        return 0;
    v = (UWORD *) ((UBYTE *) lib - 30);
    if (v[0] != 0x4ef9)
        return 0;
    return *(ULONG *) (v + 1);
}

int main(void)
{
    LONG args[7];
    struct RDArgs *rda;
    const char *name;
    ULONG delay, secs, interval, longs, waitmax, max;
    struct Process *pr;
    struct CommandLineInterface *cli;
    BPTR module;
    struct MsgPort *port;
    struct timerequest *tr;
    ULONG *data;
    ULONG *d;
    ULONG *sp;
    ULONG n, waiting, k, tries, anchor, first;
    ULONG *h;
    BPTR seg;
    BYTE oldpri;
    BPTR f;
    ULONG hdr[4];
    int rc;

    rc = RETURN_FAIL;
    port = NULL;
    tr = NULL;
    data = NULL;
    for (k = 0; k < 7; k++)
        args[k] = 0;
    rda = ReadArgs((CONST_STRPTR) "NAME/A,FILE/A,DELAY/N,SECS/N,INTERVAL/N,LONGS/N,WAITMAX/N", args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "PCProfTask");
        return RETURN_FAIL;
    }
    name = (const char *) args[0];
    delay = args[2] ? *(ULONG *) args[2] : 10;
    secs = args[3] ? *(ULONG *) args[3] : 20;
    interval = args[4] ? *(ULONG *) args[4] : 4000;
    longs = args[5] ? *(ULONG *) args[5] : 64;
    waitmax = args[6] ? *(ULONG *) args[6] : 120;
    if (interval < 500)
        interval = 500;
    if (longs < 8 || longs > 128)
        longs = 64;
    max = (secs * 1000000UL) / interval + 1;

    data = (ULONG *) AllocVec(max * (1 + longs) * 4, MEMF_ANY);
    port = CreateMsgPort();
    tr = port ? (struct timerequest *) CreateIORequest(port, sizeof(*tr)) : NULL;
    if (data == NULL || tr == NULL || OpenDevice((STRPTR) TIMERNAME, UNIT_MICROHZ, (struct IORequest *) tr, 0) != 0)
    {
        Printf("PCProfTask: no memory or no timer\n");
        if (tr != NULL)
            DeleteIORequest((struct IORequest *) tr);
        tr = NULL;
        goto out;
    }

    /* the target: polled every 0.1 s */
    pr = NULL;
    module = 0;
    for (tries = 0; tries < waitmax * 10 && pr == NULL; tries++)
    {
        Disable();
        pr = FindCmd(&SysBase->TaskReady, name);
        if (pr == NULL)
            pr = FindCmd(&SysBase->TaskWait, name);
        if (pr != NULL)
            module = ((struct CommandLineInterface *) BADDR(pr->pr_CLI))->cli_Module;
        Enable();
        if (pr == NULL)
            Delay(5);
    }
    if (pr == NULL)
    {
        Printf("PCProfTask: no command %s within %ld s\n", (LONG) name, (LONG) waitmax);
        goto closetimer;
    }
    cli = (struct CommandLineInterface *) BADDR(pr->pr_CLI);
    Delay(delay * 50);

    /* the anchors and the hunks, while the command still runs */
    Forbid();
    if (cli->cli_Module != module)
    {
        Permit();
        Printf("PCProfTask: %s ended before the sampling\n", (LONG) name);
        goto closetimer;
    }
    anchor = LibAnchor();
    first = (ULONG) BADDR(module) + 4;
    Permit();
    k = 0;
    for (seg = module; seg != 0; seg = (BPTR) h[0])
    {
        h = (ULONG *) BADDR(seg);
        Printf("hunk %ld at 0x%08lx, %ld bytes\n", (LONG) k, (LONG) (h + 1), (LONG) (h[-1] - 8));
        k++;
    }
    Printf("minigl.library vector -30 jumps to 0x%08lx\n", (LONG) anchor);

    oldpri = SetTaskPri(FindTask(NULL), (LONG) pr->pr_Task.tc_Node.ln_Pri + 20);
    n = 0;
    waiting = 0;
    while (n < max)
    {
        tr->tr_node.io_Command = TR_ADDREQUEST;
        tr->tr_time.tv_secs = interval / 1000000UL;
        tr->tr_time.tv_micro = interval % 1000000UL;
        DoIO((struct IORequest *) tr);
        Disable();
        if (cli->cli_Module != module
            || !(InList(&SysBase->TaskReady, &pr->pr_Task) || InList(&SysBase->TaskWait, &pr->pr_Task)))
        {
            Enable();
            break;
        }
        d = data + n * (1 + longs);
        d[0] = pr->pr_Task.tc_State;
        if (pr->pr_Task.tc_State == TS_WAIT)
            waiting++;
        sp = (ULONG *) pr->pr_Task.tc_SPReg;
        for (k = 0; k < longs; k++)
            d[1 + k] = sp[k];
        n++;
        Enable();
    }
    SetTaskPri(FindTask(NULL), oldpri);

    f = Open((STRPTR) args[1], MODE_NEWFILE);
    if (f != 0)
    {
        hdr[0] = 0x50524f46UL;                      /* 'PROF' */
        hdr[1] = anchor;
        hdr[2] = first;
        hdr[3] = n;
        Write(f, hdr, sizeof(hdr));
        Write(f, data, (LONG) (n * (1 + longs) * 4));
        Close(f);
        rc = RETURN_OK;
    }
    Printf("profile: %ld samples (%ld with the task waiting) to %s\n", (LONG) n, (LONG) waiting,
           (LONG) args[1]);

closetimer:
    CloseDevice((struct IORequest *) tr);
    DeleteIORequest((struct IORequest *) tr);
out:
    if (port != NULL)
        DeleteMsgPort(port);
    if (data != NULL)
        FreeVec(data);
    FreeArgs(rda);
    return rc;
}
