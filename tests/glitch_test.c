// Host-side test of the cyw43 binding on a bus that misbehaves the way the real one does: now and then a single read returns
// something else (a stale word, zeros, or an error code). Nothing may be reported as lost, and nothing wrong may be written.
// Build+run: cc -Isrc -Itests/stub tests/glitch_test.c src/cyw43439_bt_sco_fix*.c src/cyw43439_bt_sco_hci.c -o /tmp/glitch_test && /tmp/glitch_test
#include <stdio.h>
#include <string.h>
#include "cyw43439_bt_sco_fix.h"
#include "cyw43_ll.h"

#define BASE   0x19000000u
#define ENABLE 0x310208u        /* patchram enable bits, slots 32-63 */

static uint8_t mem[0x1000000];
static uint32_t reads, glitch_every, glitches, last_word;
static enum { STALE, ZERO, FAIL } kind;

int cyw43_ll_read_backplane_mem(cyw43_ll_t *self, uint32_t addr, uint32_t len, uint8_t *buf) {
    (void)self;
    uint32_t good;
    memcpy(&good, mem + (addr - BASE), 4);
    uint32_t v = good;
    int ret = 0;
    if (glitch_every && ++reads % glitch_every == 0) {
        glitches++;
        v = kind == STALE ? last_word : 0;
        if (kind == FAIL) ret = -1;
    }
    last_word = good;
    memcpy(buf, &v, len);
    return ret;
}

int cyw43_ll_write_backplane_mem(cyw43_ll_t *self, uint32_t addr, uint32_t len, const uint8_t *buf) {
    (void)self;
    memcpy(mem + (addr - BASE), buf, len);
    return 0;
}

static uint32_t word(uint32_t a) { uint32_t v; memcpy(&v, mem + a, 4); return v; }
static void put(uint32_t a, uint32_t v) { memcpy(mem + a, &v, 4); }

static int fails;
#define CK(x) do { if (!(x)) { printf("FAIL line %d (kind %d, every %u): %s\n", __LINE__, kind, glitch_every, #x); fails++; } } while (0)

static void fresh_core(void) {
    static const uint32_t sig[][2] = {{0x5AEE8, 0x48154601}, {0x5FAAC, 0xD0642907}, {0x44130, 0xD00C2843}, {0x5FD5C, 0xBD102002},
                                      {0x37B04, 0xB4304BA5}, {0x38704, 0x69454604}, {0x5B1FC, 0x0005F819}};
    memset(mem, 0, sizeof mem);
    put(0, 0x200400); put(4, 0x1dd);
    for (unsigned i = 0; i < sizeof sig / sizeof *sig; i++) put(sig[i][0], sig[i][1]);
}

int main(void) {
    const uint32_t our_slots = 1u << (51 - 32) | 1u << (52 - 32) | 1u << (55 - 32) | 1u << (56 - 32) | 1u << (57 - 32) | 1u << (58 - 32) | 1u << (61 - 32);
    static const uint32_t every[] = {0, 1009, 97, 11, 7};
    for (int k = STALE; k <= FAIL; k++) for (unsigned e = 0; e < sizeof every / sizeof *every; e++) {
        kind = k; glitch_every = 0; reads = 0;
        fresh_core();
        glitch_every = every[e];
        CK(cyw43439_bt_sco_apply_all_cyw43(0, CYW43439_SCO_POOL_DEFAULT) == CYW43439_SCO_FIX_OK);
        CK(word(ENABLE) == our_slots);                                  /* read-modify-write must not enable anything else */
        for (int s = 0; s < 2000; s++) {                                /* about half an hour of a 1 Hz health check */
            cyw43439_sco_hci_stats_t st;
            cyw43439_sco_hci_diag_t d;
            cyw43439_bt_sco_hci_read_stats_cyw43(0, &st);
            cyw43439_bt_sco_hci_read_diag_cyw43(0, &d);
            if (!st.valid || !st.active || !d.valid || d.hooks_mask != CYW43439_SCO_HOOKS_MASK_FULL ||
                cyw43439_bt_sco_poll_cyw43(0, CYW43439_SCO_POOL_DEFAULT) != CYW43439_SCO_POLL_NONE ||
                cyw43439_bt_sco_probe_cyw43(0) != CYW43439_SCO_STATE_APPLIED) {
                printf("FAIL (kind %d, every %u): healthy patch reported as lost at check %d\n", kind, glitch_every, s);
                fails++;
                break;
            }
        }
        CK(cyw43439_bt_sco_reset_count() == 0);
    }
    /* a real loss must still be seen */
    glitch_every = 97; kind = STALE;
    put(ENABLE, 0);
    CK(!cyw43439_bt_sco_hci_is_active_cyw43(0));
    CK(cyw43439_bt_sco_poll_cyw43(0, CYW43439_SCO_POOL_DEFAULT) == CYW43439_SCO_POLL_RESET_RECOVERED);
    CK(word(ENABLE) == our_slots);
    printf(fails ? "FAILED (%d)\n" : "ALL OK\n", fails);
    return fails != 0;
}
