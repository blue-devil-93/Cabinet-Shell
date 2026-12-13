/*
 * uninstall_list - the "Programs and Features" list, read from the registry.
 *
 * Both uninstallers (uninstall.cpp and uninstall-gshell.cpp) enumerated
 * HKEY_LOCAL_MACHINE and HKEY_CURRENT_USER with their own copy of the same
 * forty lines.  The registry walk lives here now; the programs only decide
 * how to draw the list.
 *
 * Strings are UTF-16 (wchar_t on Windows), copied into one g_malloc'd array.
 */
#ifndef UNINSTALL_LIST_H
#define UNINSTALL_LIST_H

#include <glib.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    wchar_t *name;      /* DisplayName, never NULL */
    wchar_t *command;   /* UninstallString, never NULL */
    wchar_t *icon_path; /* DisplayIcon, NULL when the entry has none */
} PtkUninstallEntry;

/* Read every entry that has both a DisplayName and an UninstallString.
 * Returns a newly allocated array (g_free it with the function below) and
 * stores the length in *count.  Returns NULL when the list is empty. */
PtkUninstallEntry *ptk_uninstall_entries_read (guint *count);

void ptk_uninstall_entries_free (PtkUninstallEntry *entries, guint count);

#ifdef __cplusplus
}
#endif

#endif /* UNINSTALL_LIST_H */
