// Sheet parse vs cascade time and page-arena bytes for one site fixture (run from the repo root):
//   gcc -O2 -D_GNU_SOURCE -funsigned-char -Isrc/c tests/measure/style_split.c src/c/{arena,html_tokenizer,html_tree,dom,layout,selector,form,image,css,style}.c -lm
//   ./a.out wikipedia
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "style.h"
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }
static char *slurp(const char *p, size_t *n) { FILE *f = fopen(p, "rb"); if (!f) return NULL; fseek(f, 0, SEEK_END); long s = ftell(f); fseek(f, 0, SEEK_SET); char *b = malloc(s + 1); *n = fread(b, 1, s, f); fclose(f); return b; }
int main(int c, char **v) {
  char path[512]; size_t n; snprintf(path, sizeof path, "tests/fixtures/sites/%s.html", v[1]); char *h = slurp(path, &n);
  char *sheets[8]; size_t lens[8]; int k = 0; for (; k < 8; k++) { snprintf(path, sizeof path, "tests/fixtures/sites/%s.%d.css", v[1], k); if (!(sheets[k] = slurp(path, &lens[k]))) break; }
  MediaEnvironment e = {412, 800, 2.625f};
  for (int run = 0; run < 5; run++) {
    Document *d = html_parse(h, n); for (int i = 0; i < k; i++) style_set_link_sheet(d, i, sheets[i], lens[i]);
    size_t a0 = d->arena->pushed_bytes; double t0 = now(); style_collect_inline_sheets(d); double t1 = now(); size_t a1 = d->arena->pushed_bytes;
    style_compute(d, &e); double t2 = now(); size_t a2 = d->arena->pushed_bytes;
    uint32_t elements = 0; for (uint32_t i = 0; i < d->node_count; i++) elements += d->nodes[i].kind == NODE_ELEMENT;
    CssStyle *s = style_sheets(style_set(d));
    if (run == 4) printf("%s: parse %.0f us +%zu B (rules %u decls %u) | cascade %.0f us +%zu B, %u nodes %u elements\n", v[1], t1 - t0, a1 - a0, s->rule_count, s->declaration_count, t2 - t1, a2 - a1, d->node_count, elements);
    document_destroy(d); }
}
