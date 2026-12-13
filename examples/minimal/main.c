// Minimal use of cyw43439-btpatch: apply once, then poll for controller resets.
// In a real HFP app, do the apply at HCI_STATE_WORKING (BT firmware loaded, before the first SCO) and the poll
// from a ~1 Hz timer, both inside cyw43_thread_enter()/exit() (or already on the cyw43 context).
#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "cyw43439_bt_sco_fix.h"

static void on_reset(void *user) { (void)user; printf("controller reset; patch re-applied - drop and redo SCO\n"); }

int main(void) {
    stdio_init_all();
    cyw43_arch_init();   // NOTE: the BT firmware is only loaded once BTstack powers HCI on (hci_power_control)
    // ... btstack init / hci_power_control(HCI_POWER_ON); wait for HCI_STATE_WORKING, then:
    cyw43_thread_enter();
    cyw43439_sco_fix_result_t r = cyw43439_bt_sco_apply_all_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT);
    cyw43_thread_exit();
    printf("btpatch %s: %s\n", cyw43439_btpatch_version(), cyw43439_sco_fix_result_str(r));
    cyw43439_bt_sco_set_reset_callback(on_reset, NULL);
    for (;;) {
        cyw43_thread_enter();
        cyw43439_bt_sco_poll_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT);   // re-applies after a reset
        cyw43_thread_exit();
        sleep_ms(1000);
    }
}
