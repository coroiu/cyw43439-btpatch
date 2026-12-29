/* Host-test stand-in for the cyw43 driver header: only what cyw43439_bt_sco_fix_cyw43.c uses. */
#ifndef TEST_STUB_CYW43_LL_H
#define TEST_STUB_CYW43_LL_H
#include <stdint.h>
typedef struct { int unused; } cyw43_ll_t;
int cyw43_ll_read_backplane_mem(cyw43_ll_t *self, uint32_t addr, uint32_t len, uint8_t *buf);
int cyw43_ll_write_backplane_mem(cyw43_ll_t *self, uint32_t addr, uint32_t len, const uint8_t *buf);
#endif
