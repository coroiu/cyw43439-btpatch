// Complete, minimal example of how to ADD and MAINTAIN the cyw43439-btpatch SCO fix in a BTstack app:
//
//   1. ADD:      apply once when BTstack reports HCI_STATE_WORKING (BT firmware loaded, before any SCO link).
//   2. MAINTAIN: poll ~1 Hz; if the controller silently reset (the patch lives in controller RAM and is lost),
//                poll() re-applies it for you and calls on_reset(). Your app must then drop and redo any SCO link.
//   3. OBSERVE:  read_stats() gives playback/mic glitch counters; the log callback names any failing step.
//
// Never touch the patch API before the first HCI_STATE_WORKING (the cyw43 bus is not usable yet; a read faults).
// BTstack's cyw43 run loop already executes on the cyw43 async context, so no extra locking is needed here
// (wrapping calls in cyw43_thread_enter()/exit() would also be harmless: it is recursive).
#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "btstack.h"
#include "cyw43439_bt_sco_fix.h"

#define BT_LL (&cyw43_state.cyw43_ll)

static btstack_packet_callback_registration_t hci_cb;
static btstack_timer_source_t poll_timer;
static bool hci_up;                       // true between the first HCI_STATE_WORKING and HCI power-off

static void log_cb(const char *msg, void *user) { (void)user; printf("btpatch: %s\n", msg); }

// Called from inside poll() after a controller reset has been detected AND the patch re-applied.
static void on_reset(void *user) {
    (void)user;
    printf("btpatch: controller reset recovered (#%lu) - drop and re-establish any SCO/HFP link now\n",
           (unsigned long)cyw43439_bt_sco_reset_count());
    // e.g. gap_disconnect(...) / hfp_ag_release_audio_connection(...), then reconnect
}

static void apply_patch(void) {
    cyw43439_sco_state_t before = cyw43439_bt_sco_probe_cyw43(BT_LL);          // read-only
    printf("btpatch %s: probe = %s\n", cyw43439_btpatch_version(), cyw43439_sco_state_str(before));
    cyw43439_sco_fix_result_t r = cyw43439_bt_sco_apply_all_cyw43(BT_LL, CYW43439_SCO_POOL_DEFAULT);
    printf("btpatch: apply = %s\n", cyw43439_sco_fix_result_str(r));
    // ERR_SIGNATURE => unknown firmware build: the controller is left untouched, SCO will not work (and will crash the
    // controller as in pico-sdk#1461); do not start HFP audio. ERR_SLOT_BUSY => another patch owns a slot we need.
}

static void poll_handler(btstack_timer_source_t *ts) {
    if (hci_up) {
        cyw43439_bt_sco_poll_cyw43(BT_LL, CYW43439_SCO_POOL_DEFAULT);          // re-applies after a reset, fires on_reset()
        static int n;
        if (++n % 10 == 0) {                                                   // every 10 s: health line
            cyw43439_sco_hci_stats_t st;
            cyw43439_bt_sco_hci_read_stats_cyw43(BT_LL, &st);
            printf("btpatch: valid=%d active=%d tx_overflow=%lu tx_underrun=%lu mic_skipped=%lu resets=%lu\n", st.valid, st.active,
                   (unsigned long)st.tx_overflow, (unsigned long)st.tx_underrun, (unsigned long)st.mic_skipped,
                   (unsigned long)cyw43439_bt_sco_reset_count());
        }
    }
    btstack_run_loop_set_timer(ts, 1000);
    btstack_run_loop_add_timer(ts);
}

static void packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != BTSTACK_EVENT_STATE) return;
    switch (btstack_event_state_get_state(packet)) {
        case HCI_STATE_WORKING: hci_up = true; apply_patch(); break;           // ADD (idempotent: re-apply while live = OK)
        case HCI_STATE_OFF:     hci_up = false; break;                         // stop touching the backplane
        default: break;
    }
}

int main(void) {
    stdio_init_all();
    if (cyw43_arch_init()) { printf("cyw43_arch_init failed\n"); return 1; }
    cyw43439_bt_sco_set_log_callback(log_cb, NULL);
    cyw43439_bt_sco_set_log_level(1);                  // 1 = also log successes; 0 = failures only
    cyw43439_bt_sco_set_reset_callback(on_reset, NULL);

    l2cap_init();                                      // + your HFP/SCO setup (see firmware/main.c for a full AG example)
    hci_cb.callback = &packet_handler;
    hci_add_event_handler(&hci_cb);

    btstack_run_loop_set_timer_handler(&poll_timer, poll_handler);
    btstack_run_loop_set_timer(&poll_timer, 1000);
    btstack_run_loop_add_timer(&poll_timer);

    hci_power_control(HCI_POWER_ON);
    btstack_run_loop_execute();
    return 0;
}
