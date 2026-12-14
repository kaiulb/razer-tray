/* nvdrs.h - enumerate application entries of the NVIDIA driver profile database (read-only). */
#pragma once
#include <windows.h>

typedef struct {
    const wchar_t *profile;         /* profile name, e.g. "Overwatch 2" */
    const wchar_t *exe;             /* exe name or relative path, e.g. "overwatch.exe" */
    const wchar_t *friendly;
    const wchar_t *launcher;
    const wchar_t *file_in_folder;  /* ':'-separated files that must exist next to the exe */
    int predefined, is_metro, is_cmdline;
} nvdrs_app;

typedef void (*nvdrs_cb)(const nvdrs_app *app, void *ctx);

/* Calls cb for every application of every profile. Returns the number of entries, <0 on error
 * (-1 no NVIDIA driver / nvapi64.dll, -2 missing DRS functions, -3 session, -4 load). */
int nvdrs_enum(nvdrs_cb cb, void *ctx);
