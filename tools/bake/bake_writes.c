/* Host tool: runs the library's own apply_all against a recording fake backplane and prints the resulting writes
 * as "addr value" hex lines, in order, for bake_btfw.py to turn into firmware-blob records. Reusing the library
 * code means the baked patch cannot drift from the runtime patch. Contains no vendor data: the "ROM" the library
 * checks (vector table + hook-site signatures) is faked from the same constants the library already carries.
 * Build: cc -I<src> bake_writes.c <src>/cyw43439_bt_sco_fix.c <src>/cyw43439_bt_sco_hci.c -o bake_writes
 * Usage: bake_writes [1conn|default|3conn] */
#include <stdio.h>
#include <string.h>
#include "cyw43439_bt_sco_fix.h"
static uint32_t mem[0x1000000 / 4];
static struct { uint32_t a, v; } log_[512]; static unsigned nlog;
static uint32_t rd(void *c, uint32_t a) { (void)c; return mem[a / 4]; }
static void wr(void *c, uint32_t a, uint32_t v) { (void)c; mem[a / 4] = v; if (nlog < 512) { log_[nlog].a = a; log_[nlog].v = v; nlog++; } }
static void lg(const char *m, void *u) { (void)u; fprintf(stderr, "bake: %s\n", m); }
int main(int argc, char **argv) {
    cyw43439_sco_pool_size_t sz = CYW43439_SCO_POOL_DEFAULT;
    if (argc > 1) { if (!strcmp(argv[1], "1conn")) sz = CYW43439_SCO_POOL_1CONN; else if (!strcmp(argv[1], "3conn")) sz = CYW43439_SCO_POOL_3CONN; }
    cyw43439_bt_sco_set_log_callback(lg, 0);
    static const uint32_t sig[][2] = {{0x5AEE8,0x48154601},{0x5FAAC,0xD0642907},{0x44130,0xD00C2843},{0x5FD5C,0xBD102002},{0x37B04,0xB4304BA5},{0x38704,0x69454604},{0x5B1FC,0x0005F819}};
    mem[0] = 0x200400; mem[1] = 0x1dd;           /* passes core_ready */
    for (unsigned i = 0; i < 7; i++) mem[sig[i][0] / 4] = sig[i][1];
    if (cyw43439_bt_sco_apply_all(rd, wr, 0, sz) != CYW43439_SCO_FIX_OK) { fprintf(stderr, "bake: apply failed\n"); return 1; }
    /* last write wins per address, keep first-seen order; the enable-bitmap writes must stay last */
    for (unsigned i = 0; i < nlog; i++) {
        unsigned later = 0; for (unsigned j = i + 1; j < nlog; j++) if (log_[j].a == log_[i].a) later = 1;
        if (!later) printf("%06x %08x\n", log_[i].a, log_[i].v);
    }
    return 0;
}
