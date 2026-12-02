/*
 * rgpdos.c -- the preferences editor's files: ENV: and ENVARC: variables
 * read, written and deleted as plain files (what SetEnv does), and the
 * RadeonGL* names of a directory. The host test (test/host/test_prefs.c)
 * puts its own functions of the same names under rgpvars.c.
 *
 * Written straight over the name with MODE_NEWFILE, never beside and
 * renamed: on AmigaOS 3.2 ENV: is a link onto ENVARC:, where a rename onto
 * a name fails with "object exists" (memory env-link-delete-rename).
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "rgprefs.h"

LONG PD_Read(const char *path, char *buf, LONG max)
{
    BPTR fh;
    LONG n;

    fh = Open((STRPTR) path, MODE_OLDFILE);
    if (fh == 0)
        return -1;
    n = Read(fh, buf, max);
    Close(fh);
    return (n < 0) ? -1 : n;
}

BOOL PD_Write(const char *path, const char *text)
{
    BPTR fh;
    LONG n;
    LONG len;

    fh = Open((STRPTR) path, MODE_NEWFILE);
    if (fh == 0)
        return FALSE;
    len = (LONG) PS_Len(text);
    n = Write(fh, (APTR) text, len);
    if (!Close(fh))
        return FALSE;
    return (BOOL) (n == len);
}

BOOL PD_Delete(const char *path)
{
    return (BOOL) (DeleteFile((STRPTR) path) != 0);
}

BOOL PD_Exists(const char *path)
{
    BPTR lock;

    lock = Lock((STRPTR) path, ACCESS_READ);
    if (lock == 0)
        return FALSE;
    UnLock(lock);
    return TRUE;
}

/* the files of dir whose names start with RadeonGL (no subdirectories) */
void PD_Scan(const char *dir, void (*f)(const char *name))
{
    struct FileInfoBlock *fib;
    BPTR lock;

    lock = Lock((STRPTR) dir, ACCESS_READ);
    if (lock == 0)
        return;
    fib = (struct FileInfoBlock *) AllocDosObject(DOS_FIB, NULL);
    if (fib != NULL)
    {
        if (Examine(lock, fib))
            while (ExNext(lock, fib))
                if (fib->fib_DirEntryType < 0 && PS_Prefix(fib->fib_FileName, "RadeonGL"))
                    f(fib->fib_FileName);
        FreeDosObject(DOS_FIB, fib);
    }
    UnLock(lock);
}
