/* gamelist.h - game name lists and game library folders. Portable C (no Windows API): games.c uses it,
 * tests/unit.c tests it on any host. */
#pragma once
#include <wchar.h>

/* exe names: lowercase UTF-8 basenames */
typedef struct { char **v; int n, cap; } gl_list;

void gl_push(gl_list *x, const char *s);
void gl_sort_unique(gl_list *x);                      /* sort and drop duplicates; needed before gl_has */
void gl_free(gl_list *x);
int  gl_has(const gl_list *x, const char *s);

/* basename, lowercase (ASCII), UTF-8; returns 0 unless it ends in .exe */
int  gl_exe_key(const wchar_t *path, char *out, int cap);
/* exe names separated by ',' or ';' ("Hollow Knight.exe, b.exe"); entries that are no .exe are skipped */
void gl_add_csv(gl_list *x, const wchar_t *csv);
/* built-in names that NVIDIA lists but are no games (system, launchers, browsers, tools) */
void gl_add_deny(gl_list *x);

/* game library folders: the built-in ones plus csv ("D:\Games\, E:/More"; may be NULL) */
void gl_libs_init(const wchar_t *csv);
/* 1 if the image path lies in a library folder and not in a launcher folder inside one */
int  gl_in_lib(const wchar_t *path);
