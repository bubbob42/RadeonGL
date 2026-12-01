/*
 * rgplocale.c -- the preferences editor's strings: RadeonGL_prefs.catalog
 * (locale.library 38, optional) over the English built into rgpstr.c.
 * OpenCatalog looks in PROGDIR:Catalogs/<language>/ and LOCALE:Catalogs/
 * <language>/; the Installer puts the German one into LOCALE:. A LANGUAGE
 * argument asks for one language instead of the user's (tests).
 */

#include <exec/types.h>
#include <libraries/locale.h>
#include <proto/exec.h>
#include <proto/locale.h>

#include "rgpstr.h"

struct LocaleBase *LocaleBase = NULL;
static struct Catalog *cat = NULL;

void PS_Open(const char *language)
{
    LocaleBase = (struct LocaleBase *) OpenLibrary((STRPTR) "locale.library", 38);
    if (LocaleBase == NULL)
        return;
    if (language != NULL && language[0] != 0)
        cat = OpenCatalog(NULL, (STRPTR) "RadeonGL_prefs.catalog",
                          OC_BuiltInLanguage, (ULONG) "english", OC_Language, (ULONG) language, TAG_DONE);
    else
        cat = OpenCatalog(NULL, (STRPTR) "RadeonGL_prefs.catalog",
                          OC_BuiltInLanguage, (ULONG) "english", TAG_DONE);
}

const char *PS_Str(LONG id)
{
    if (id < 0 || id >= MSG_COUNT)
        return "";
    if (cat != NULL)
        return (const char *) GetCatalogStr(cat, id, (STRPTR) PS_Builtin[id]);
    return PS_Builtin[id];
}

void PS_Close(void)
{
    if (cat != NULL)
        CloseCatalog(cat);
    cat = NULL;
    if (LocaleBase != NULL)
        CloseLibrary((struct Library *) LocaleBase);
    LocaleBase = NULL;
}
