/* nvdrs-dump - write all NVIDIA DRS application entries as TSV (UTF-8) to stdout:
 * predefined \t profile \t exe \t friendly \t launcher \t fileInFolder \t metro \t cmdline */
#include "../src/nvdrs.h"
#include <stdio.h>

static void put(const wchar_t *w)
{
    char b[4096];
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, b, sizeof b, NULL, NULL);
    for (int i = 0; i < n - 1; i++) if (b[i] == '\t' || b[i] == '\n' || b[i] == '\r') b[i] = ' ';
    fputs(n > 0 ? b : "", stdout);
}

static void cb(const nvdrs_app *a, void *ctx)
{
    (void)ctx;
    printf("%d\t", a->predefined);
    put(a->profile);  putchar('\t');
    put(a->exe);      putchar('\t');
    put(a->friendly); putchar('\t');
    put(a->launcher); putchar('\t');
    put(a->file_in_folder);
    printf("\t%d\t%d\n", a->is_metro, a->is_cmdline);
}

int main(void)
{
    int n = nvdrs_enum(cb, NULL);
    fprintf(stderr, "entries: %d\n", n);
    return n < 0;
}
