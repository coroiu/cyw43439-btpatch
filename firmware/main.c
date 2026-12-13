// cyw43439-btpatch backplane harness: brings the CYW43439 BT core up (firmware
// downloaded, HCI WORKING) and exposes BTRD/BTDUMP/BTWR over USB-CDC.
// Addresses are BT-core addresses; host address = 0x19000000 + addr.
// Output lines keep the "debug-remote: ..." prefix so tools/bt-backplane/dump.py works.
#include "hardware/watchdog.h"
#include "cyw43439_bt_sco_fix.h"
#include "hci_transport.h"
#include "pico/btstack_hci_transport_cyw43.h"
#include <stdio.h>
#include "hci_dump.h"
#include "hci_dump_embedded_stdout.h"
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "btstack.h"
#include "pico/btstack_cyw43.h"
#include "pico/bootrom.h"
#include "pico/async_context.h"
#include "classic/hfp_ag.h"
#include "classic/sdp_util.h"
#include "classic/rfcomm.h"
#include "classic/btstack_sbc.h"
#include "classic/hfp_msbc.h"

#include <stdarg.h>
uint8_t __real_hci_send_cmd(const hci_cmd_t *cmd, ...);
uint8_t __wrap_hci_send_cmd(const hci_cmd_t *cmd, ...) {
    va_list ap, cp;
    va_start(ap, cmd);
    va_copy(cp, ap);
    if (cmd->opcode == hci_setup_synchronous_connection.opcode) {
        unsigned h = va_arg(cp, unsigned), tx = va_arg(cp, unsigned), rx = va_arg(cp, unsigned);
        unsigned lat = va_arg(cp, unsigned), vs = va_arg(cp, unsigned), re = va_arg(cp, unsigned), pt = va_arg(cp, unsigned);
        printf("WRAP setup_sync h=%04x tx=%u rx=%u lat=%04x voice=%04x retx=%02x ptypes=%04x\r\n", h, tx, rx, lat, vs, re, pt);
    }
    va_end(cp);
    uint8_t r = hci_send_cmd_va_arg(cmd, ap);
    va_end(ap);
    return r;
}
#define BP_BASE 0x19000000u
#define LINE_MAX_LEN 160

static void tohex(const uint8_t *b, long n, char *out);
static int bp_read(unsigned long addr, uint32_t n, uint8_t *buf);
#define tohex_fwd tohex
#define bp_read_fwd bp_read
static btstack_packet_callback_registration_t s_hci_cb;
static const hci_cmd_t s_vsc_sco_pcm = { 0xFC1C, "11111" };  // Write_SCO_PCM_Int_Param
static volatile bool s_working;
static volatile int s_live_wait, s_live_got;
static volatile int s_vsc_status = -1; static volatile uint16_t s_vsc_op;
static volatile uint32_t s_seq_t0;
static volatile uint32_t s_sco_pkts, s_sco_bytes;

// ---- SCO capture state ----
static bd_addr_t s_xm3;
static volatile bool s_xm3_found;
static bd_addr_t s_cand[8];
static int s_ncand;
static int s_name_idx;
static volatile bool s_slc_up;
static volatile bool s_go;          // SCOGO requested; trigger capture once SLC is up
static hci_con_handle_t s_acl = HCI_CON_HANDLE_INVALID;
static uint8_t s_codecs[] = {HFP_CODEC_CVSD, HFP_CODEC_MSBC};
static uint8_t s_sdp_buf[150];

static bool name_is_xm3(const char *n, int len) {
    char b[48];
    if (len > 47) len = 47;
    memcpy(b, n, len); b[len] = 0;
    return strstr(b, "1000X") != NULL || strstr(b, "XM3") != NULL;
}

static void found(const bd_addr_t a, const char *name, int len) {
    printf("FOUND: %s name=\"%.*s\"\r\n", bd_addr_to_str(a), len, name);
    if (name_is_xm3(name, len)) {
        memcpy(s_xm3, a, 6);
        s_xm3_found = true;
        printf("XM3 MATCH %s\r\n", bd_addr_to_str(a));
    }
}

static void request_next_name(void) {
    while (s_name_idx < s_ncand && !s_xm3_found) {
        bd_addr_t *a = &s_cand[s_name_idx++];
        printf("name request %s\r\n", bd_addr_to_str(*a));
        gap_remote_name_request(*a, 0, 0);
        return;
    }
    if (!s_xm3_found) printf("inquiry+names done: no XM3 found\r\n");
}

static void do_inquiry(void) {
    s_ncand = 0; s_name_idx = 0; s_xm3_found = false;
    printf("inquiry start (10s)\r\n");
    gap_inquiry_start(8);
}

static void do_slc(void) {
    printf("SLC connect to %s\r\n", bd_addr_to_str(s_xm3));
    hfp_ag_establish_service_level_connection(s_xm3);
}

static int s_variant; // 0 = HFP-level, 1 = HV3 legacy, 2 = EV3 eSCO
static uint32_t trigger_sco_in_btstack(void *ctx) {
    (void)ctx;
    if (s_variant == 1) {
        printf("TRIGGER setup_sync HV3 acl=%04x\r\n", s_acl);
        printf("can_send=%d\r\n", hci_can_send_command_packet_now()); int r = hci_send_cmd(&hci_setup_synchronous_connection, s_acl, 8000, 8000, 0xFFFF, 0x0060, 0xFF, 0x0020); printf("send rc=%d\r\n", r);
        return 0;
    }
    if (s_variant >= 6 && s_variant <= 8) {
        static const struct { uint16_t lat; uint8_t re; uint16_t pt; const char *n; } p[] = {
            {0x000c, 0x02, 0x0380, "S4"}, {0x000a, 0x01, 0x0380, "S3"}, {0x0007, 0x01, 0x03c8, "S1"}};
        int r = hci_send_cmd(&hci_setup_synchronous_connection, s_acl, 8000, 8000,
                             p[s_variant - 6].lat, 0x0060, p[s_variant - 6].re, p[s_variant - 6].pt);
        printf("TRIGGER eSCO %s rc=%d\r\n", p[s_variant - 6].n, r);
        return 0;
    }
    if (s_variant == 5) {
        uint8_t r = hfp_ag_activate_voice_recognition(s_acl);
        printf("TRIGGER activate_voice_recognition rc=0x%02x\r\n", r);
        return 0;
    }
    if (s_variant == 3) {
        printf("TRIGGER setup_sync mSBC-transparent(legacy cmd) acl=%04x\r\n", s_acl);
        int r = hci_send_cmd(&hci_setup_synchronous_connection, s_acl, 8000, 8000, 0x000D, 0x0043, 0x02, 0x0388);
        printf("send rc=%d\r\n", r);
        return 0;
    }
    if (s_variant == 4) {
        printf("TRIGGER enhanced_setup_sync mSBC acl=%04x\r\n", s_acl);
        int r = hci_send_cmd(&hci_enhanced_setup_synchronous_connection, s_acl, 8000, 8000,
            5, 0, 0, 5, 0, 0, 0x3c, 0x3c, 32000, 32000, 4, 0, 0, 4, 0, 0, 16, 16, 2, 2, 0, 0, 0, 0, 0, 0,
            0x000D, 0x0388, 0x02);
        printf("send rc=%d\r\n", r);
        return 0;
    }
    if (s_variant == 2) {
        printf("TRIGGER setup_sync EV3 acl=%04x\r\n", s_acl);
        printf("can_send=%d\r\n", hci_can_send_command_packet_now()); int r = hci_send_cmd(&hci_setup_synchronous_connection, s_acl, 8000, 8000, 0x000C, 0x0060, 0xFF, 0x03C8); printf("send rc=%d\r\n", r);
        return 0;
    }
    hfp_ag_outgoing_call_initiated();
    hfp_ag_outgoing_call_established();
    hfp_ag_establish_audio_connection(s_acl);
    return 0;
}

// ---- E2E mic capture (SCO RX -> RAM -> CDC) + SCO TX tone ----
#ifndef BTPATCH_AUTOFIX
#define BTPATCH_AUTOFIX 1   // apply the SCO fix at HCI_STATE_WORKING (build with 0 for the unpatched A/B)
#endif
#define REC_MAX (192u * 1024u)
static uint8_t s_rec[REC_MAX];
static volatile uint32_t s_rec_n;                 // bytes captured
static volatile bool s_rec_on;
static volatile uint32_t s_rec_pkts, s_rec_bad;   // SCO packets seen while recording / with non-OK status flags
static volatile uint32_t s_rec_nz;                // payload bytes != 0
static volatile hci_con_handle_t s_sco = HCI_CON_HANDLE_INVALID;
static volatile int s_audio_codec;                // negotiated codec (1=CVSD 2=mSBC)
static volatile bool s_audio_up;
static volatile bool s_tx_tone;
static volatile uint32_t s_cs_events, s_ncp_total;
static volatile bool s_tx_en = false;  // TXEN 0: never send SCO frames (isolates RX)
static volatile uint32_t s_tx_pkts, s_tx_err;
static uint32_t s_tone_ph;
static volatile bool s_ev_audio_est, s_ev_audio_fail;

// ---- mSBC (wideband) host codec: BTstack encoder/decoder over the SCO-over-HCI stream ----
static btstack_sbc_decoder_bluedroid_t s_sbc_ctx;
static const btstack_sbc_decoder_t *s_sbc_dec;
static volatile uint32_t s_ms_pcm, s_ms_enc_short;   // decoded PCM samples; TX frames skipped for lack of encoded bytes
static volatile int s_ms_peak;
static void msbc_pcm_cb(int16_t *data, int ns, int nc, int sr, void *ctx) {
    (void)sr; (void)ctx;
    s_ms_pcm += (uint32_t)(ns * nc);
    for (int i = 0; i < ns * nc; i++) { int a = data[i] < 0 ? -data[i] : data[i]; if (a > s_ms_peak) s_ms_peak = a; }
    if (s_rec_on && s_audio_codec == 2) {   // while recording an mSBC link, capture the DECODED 16 kHz PCM
        uint32_t n = (uint32_t)(ns * nc) * 2u;
        if (s_rec_n + n <= REC_MAX) { memcpy(s_rec + s_rec_n, data, n); s_rec_n += n; } else s_rec_on = false;
    }
}
static void msbc_start(void) {
    s_sbc_dec = btstack_sbc_decoder_bluedroid_init_instance(&s_sbc_ctx);
    s_sbc_dec->configure(&s_sbc_ctx, SBC_MODE_mSBC, &msbc_pcm_cb, NULL);
    hfp_msbc_init();
    s_ms_pcm = s_ms_enc_short = 0; s_ms_peak = 0;
}
static int s_apply_rc;
static cyw43439_sco_hci_stats_t s_pst;
static uint32_t apply_cb(void *c) { (void)c; CYW43_THREAD_ENTER s_apply_rc = (int)cyw43439_bt_sco_apply_all_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT); CYW43_THREAD_EXIT return 0; }
static uint32_t pstat_cb(void *c) { (void)c; CYW43_THREAD_ENTER cyw43439_bt_sco_hci_read_stats_cyw43(&cyw43_state.cyw43_ll, &s_pst); CYW43_THREAD_EXIT return 0; }
static uint32_t kick_cb(void *c) { (void)c; hci_request_sco_can_send_now_event(); return 0; }
static void sco_tx_frame(void) {
    if (!s_audio_up || s_sco == HCI_CON_HANDLE_INVALID || !s_tx_en) return;
    int plen = hci_get_sco_packet_length_for_connection(s_sco);
    if (plen <= 3 || plen > 3 + 255) { s_tx_err++; return; }
    uint16_t len = (uint16_t)(plen - 3);
    uint8_t *pk = NULL;
    if (s_audio_codec == 2) {   // mSBC: 120 samples (7.5 ms @ 16 kHz) per encoded 60-byte frame
        int16_t pcm[120];
        for (int k = 0; k < 120; k++) {
            s_tone_ph += 440u * 65536u / 16000u;
            int16_t v = (int16_t)(600.0f * ((s_tone_ph & 0xFFFF) < 0x8000 ? ((float)(s_tone_ph & 0x7FFF) / 0x4000 - 1.0f) : (1.0f - (float)(s_tone_ph & 0x7FFF) / 0x4000)));
            pcm[k] = s_tx_tone ? v : 0;
        }
        while (hfp_msbc_num_bytes_in_stream() < (int)len && hfp_msbc_can_encode_audio_frame_now()) hfp_msbc_encode_audio_frame(pcm);
        if (hfp_msbc_num_bytes_in_stream() < (int)len) { s_ms_enc_short++; hci_request_sco_can_send_now_event(); return; }
        hci_reserve_packet_buffer();
        pk = hci_get_outgoing_packet_buffer();
        hfp_msbc_read_from_stream(pk + 3, (int)len);
        little_endian_store_16(pk, 0, s_sco);
        pk[2] = (uint8_t)len;
        if (hci_send_sco_packet_buffer(plen) == ERROR_CODE_SUCCESS) s_tx_pkts++; else s_tx_err++;
        hci_request_sco_can_send_now_event();
        return;
    }
    hci_reserve_packet_buffer();
    pk = hci_get_outgoing_packet_buffer();
    for (uint16_t i = 0; i + 1 < len; i += 2) {   // 440 Hz, 8 kHz 16-bit LE (CVSD voice setting 0x60)
        s_tone_ph += 440u * 65536u / 8000u;
        int16_t v = (int16_t)(600.0f * ((s_tone_ph & 0xFFFF) < 0x8000 ? ((float)(s_tone_ph & 0x7FFF) / 0x4000 - 1.0f) : (1.0f - (float)(s_tone_ph & 0x7FFF) / 0x4000)));
        if (!s_tx_tone) v = 0;
        pk[3 + i] = (uint8_t)v; pk[3 + i + 1] = (uint8_t)((uint16_t)v >> 8);
    }
    little_endian_store_16(pk, 0, s_sco);
    pk[2] = (uint8_t)len;
    if (hci_send_sco_packet_buffer(plen) == ERROR_CODE_SUCCESS) s_tx_pkts++; else s_tx_err++;
    hci_request_sco_can_send_now_event();
}

static void hci_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (type == HCI_SCO_DATA_PACKET) {
        s_sco_pkts++; s_sco_bytes += size;
        if (s_audio_codec == 2 && s_sbc_dec && size > 3) {
            if (((packet[1] >> 4) & 3u) != 0) s_rec_bad++;
            s_rec_pkts += s_rec_on;
            s_sbc_dec->decode_signed_16(&s_sbc_ctx, (packet[1] >> 4) & 3, packet + 3, size - 3);
        } else if (s_rec_on && size > 3) {
            uint32_t len = packet[2];
            if (len > size - 3u) len = size - 3u;
            s_rec_pkts++;
            if (((packet[1] >> 4) & 3u) != 0) s_rec_bad++;
            if (s_rec_n + len <= REC_MAX) {
                memcpy(s_rec + s_rec_n, packet + 3, len);
                s_rec_n += len;
                for (uint32_t i = 0; i < len; i++) if (packet[3 + i]) s_rec_nz++;
            } else s_rec_on = false;
        }
        if (s_sco_pkts <= 24) { char hx[24 * 3 + 1]; int n = size > 4 + 20 ? 24 : (int)size; tohex(packet, n, hx);
            printf("SCO RX pkt#%lu size=%u h=%04x : %s\r\n", (unsigned long)s_sco_pkts, size, (unsigned)(little_endian_read_16(packet, 0) & 0x0fff), hx); }
        return;
    }
    if (type != HCI_EVENT_PACKET) return;
    uint8_t ev = hci_event_packet_get_type(packet);
    if (ev == 0x0e && (little_endian_read_16(packet, 3) & 0xFC00) == 0xFC00) {
        s_vsc_op = little_endian_read_16(packet, 3); s_vsc_status = packet[5];
        printf("EV CC vendor op=%04x status=0x%02x\r\n", s_vsc_op, packet[5]);
    }
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0x1001 && s_live_wait) { s_live_wait = 0; s_live_got = 1; }
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0x1001)
        printf("EV CC local_version t=%lums status=0x%02x hci_ver=%u hci_rev=%04x lmp=%u mfg=%04x lmp_sub=%04x\r\n", (unsigned long)((time_us_32() - s_seq_t0) / 1000), packet[5], packet[6], little_endian_read_16(packet, 7), packet[9], little_endian_read_16(packet, 10), little_endian_read_16(packet, 12));
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0x1009)
        printf("EV CC bd_addr t=%lums status=0x%02x\r\n", (unsigned long)((time_us_32() - s_seq_t0) / 1000), packet[5]);
    if (ev == 0x10 || ev == 0x05)
        printf("EV HW_ERR/DISC %02x t=%lums\r\n", ev, (unsigned long)((time_us_32() - s_seq_t0) / 1000));
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0x1405)
        printf("EV CMD_COMPLETE read_rssi status=0x%02x h=%04x rssi=%d\r\n", packet[5], little_endian_read_16(packet, 6), (int8_t)packet[8]);
    if (ev == 0x0f && little_endian_read_16(packet, 4) == 0x041D)
        printf("EV CMD_STATUS read_remote_ver status=0x%02x\r\n", packet[2]);
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0x0C03) { s_vsc_op = 0x0C03; s_vsc_status = packet[5]; printf("EV CC HCI_Reset status=0x%02x\r\n", packet[5]); }
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0x0C1A) { s_vsc_op = 0x0C1A; s_vsc_status = packet[5]; }
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0x1802) { s_vsc_op = 0x1802; s_vsc_status = packet[5]; }
    if (ev == 0x0e && (little_endian_read_16(packet, 3) == 0xFC6D || little_endian_read_16(packet, 3) == 0xFC1C)) {
        s_vsc_op = little_endian_read_16(packet, 3); s_vsc_status = packet[5];
    }
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0xFC1C)
        printf("EV CMD_COMPLETE 0xFC1C status=0x%02x\r\n", packet[5]);
    if (ev == 0x0e && little_endian_read_16(packet, 3) == 0x1005)
        printf("EV CC read_buffer_size status=0x%02x acl_len=%u sco_len=%u acl_num=%u sco_num=%u\r\n", packet[5], little_endian_read_16(packet, 6), packet[8], little_endian_read_16(packet, 9), little_endian_read_16(packet, 11));
    if (ev == 0x2c) {
        printf("EV SYNC_CONN_COMPLETE detail:"); for (int i = 0; i < packet[1] + 2 && i < 24; i++) printf(" %02x", packet[i]); printf("\r\n");
    }
    if (ev == 0x10) printf("EV HARDWARE_ERROR code=0x%02x\r\n", packet[2]);
    if (ev == 0x13 && s_audio_up) {
        for (int i = 0; i < packet[2]; i++) {
            uint16_t h = little_endian_read_16(packet, 3 + 2 * i), n = little_endian_read_16(packet, 3 + 2 * packet[2] + 2 * i);
            if (h == s_sco) { s_ncp_total += n; static uint32_t ncp; ncp = s_ncp_total; if ((ncp & 31) == 1) printf("EV NCP sco completed_total=%lu\r\n", (unsigned long)ncp); }
        }
    }
    if (ev != 0x6e && ev != 0x6f && ev != 0x13 && ev != 0x0e) printf("ev %02x\r\n", ev);
    switch (ev) {
    case BTSTACK_EVENT_STATE:
        s_working = btstack_event_state_get_state(packet) == HCI_STATE_WORKING;
        if (s_working) {
            printf("BT: HCI_STATE_WORKING\r\n");
#if BTPATCH_AUTOFIX
            cyw43439_sco_fix_result_t fr;
            CYW43_THREAD_ENTER
            fr = cyw43439_bt_sco_apply_all_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT);
            CYW43_THREAD_EXIT
            printf("AUTOFIX result=%d\r\n", (int)fr);
#else
            printf("AUTOFIX disabled (unpatched build)\r\n");
#endif
        }
        break;
    case HCI_EVENT_SCO_CAN_SEND_NOW:
        s_cs_events++;
        sco_tx_frame();
        break;
    case GAP_EVENT_INQUIRY_RESULT: {
        bd_addr_t a;
        gap_event_inquiry_result_get_bd_addr(packet, a);
        uint32_t cod = gap_event_inquiry_result_get_class_of_device(packet);
        if (gap_event_inquiry_result_get_name_available(packet)) {
            found(a, (const char *)gap_event_inquiry_result_get_name(packet), gap_event_inquiry_result_get_name_len(packet));
        } else {
            printf("inq %s cod=%06lx (no name)\r\n", bd_addr_to_str(a), (unsigned long)cod);
            if (((cod >> 8) & 0x1f) == 4 && s_ncand < 8) memcpy(s_cand[s_ncand++], a, 6);
        }
        break; }
    case GAP_EVENT_INQUIRY_COMPLETE:
        printf("inquiry complete, xm3_found=%d\r\n", s_xm3_found);
        if (!s_xm3_found) request_next_name();
        break;
    case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE: {
        bd_addr_t a;
        hci_event_remote_name_request_complete_get_bd_addr(packet, a);
        if (hci_event_remote_name_request_complete_get_status(packet) == 0) {
            const char *nm = (const char *)hci_event_remote_name_request_complete_get_remote_name(packet);
            found(a, nm, (int)strlen(nm));
        }
        if (!s_xm3_found) request_next_name();
        break; }
    case GAP_EVENT_DEDICATED_BONDING_COMPLETED: break;
    case HCI_EVENT_PIN_CODE_REQUEST: {
        bd_addr_t a; hci_event_pin_code_request_get_bd_addr(packet, a);
        printf("PIN request -> 0000\r\n");
        gap_pin_code_response(a, "0000");
        break; }
    case HCI_EVENT_USER_CONFIRMATION_REQUEST: {
        bd_addr_t a; hci_event_user_confirmation_request_get_bd_addr(packet, a);
        printf("SSP confirm -> yes\r\n");
        hci_send_cmd(&hci_user_confirmation_request_reply, a);
        break; }
    case HCI_EVENT_CONNECTION_COMPLETE:
        printf("EV ACL connection complete status=0x%02x handle=%04x linktype=%u\r\n", hci_event_connection_complete_get_status(packet), little_endian_read_16(packet, 3), packet[11]);
        break;
    case HCI_EVENT_COMMAND_STATUS: {
        uint16_t op = hci_event_command_status_get_command_opcode(packet);
        if (op == hci_setup_synchronous_connection.opcode || op == hci_accept_synchronous_connection.opcode ||
            op == hci_enhanced_setup_synchronous_connection.opcode)
            printf("EV CMD_STATUS sync opcode=%04x status=0x%02x\r\n", op, hci_event_command_status_get_status(packet));
        break; }
    case HCI_EVENT_READ_REMOTE_VERSION_INFORMATION_COMPLETE:
        printf("EV READ_REMOTE_VERSION_COMPLETE status=0x%02x\r\n", packet[2]);
        break;
    case HCI_EVENT_SYNCHRONOUS_CONNECTION_COMPLETE:
        printf("EV SYNC_CONN_COMPLETE status=0x%02x\r\n", hci_event_synchronous_connection_complete_get_status(packet));
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        printf("EV DISCONNECT reason=0x%02x\r\n", hci_event_disconnection_complete_get_reason(packet));
        break;
    case HCI_EVENT_HFP_META:
        printf("HFP sub %02x\r\n", hci_event_hfp_meta_get_subevent_code(packet));
        switch (hci_event_hfp_meta_get_subevent_code(packet)) {
        case HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_ESTABLISHED: {
            uint8_t st = hfp_subevent_service_level_connection_established_get_status(packet);
            printf("HFP SLC established status=0x%02x\r\n", st);
            if (st == 0) {
                s_acl = hfp_subevent_service_level_connection_established_get_acl_handle(packet);
                s_slc_up = true;
            }
            break; }
        case HFP_SUBEVENT_VOICE_RECOGNITION_ACTIVATED:
            printf("HFP VR ACTIVATED status=0x%02x -> establish audio\r\n", packet[5]);
            hfp_ag_establish_audio_connection(s_acl);
            break;
        case HFP_SUBEVENT_AUDIO_CONNECTION_ESTABLISHED:
            printf("HFP AUDIO established status=0x%02x\r\n", hfp_subevent_audio_connection_established_get_status(packet));
            if (hfp_subevent_audio_connection_established_get_status(packet) == 0) {
                s_sco = hfp_subevent_audio_connection_established_get_sco_handle(packet);
                s_audio_codec = hfp_subevent_audio_connection_established_get_negotiated_codec(packet);
                if (s_audio_codec == 2) msbc_start();
                s_audio_up = true; s_ev_audio_est = true;
                printf("HFP AUDIO up sco=0x%04x codec=%d\r\n", s_sco, s_audio_codec);
                hci_request_sco_can_send_now_event();
            } else s_ev_audio_fail = true;
            break;
        case HFP_SUBEVENT_AUDIO_CONNECTION_RELEASED: printf("HFP AUDIO released\r\n"); s_audio_up = false; s_sco = HCI_CON_HANDLE_INVALID; if (s_audio_codec == 2) hfp_msbc_deinit(); break;
        case HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_RELEASED: printf("HFP SLC released\r\n"); s_slc_up = false; break;
        default: break;
        }
        break;
    default: break;
    }
}

#define CAP_ADDR 0x204140u
#define CAP_LEN 0xE0u
#define MAXSNAP 8
static uint8_t s_base[CAP_LEN];
static uint8_t s_snap[MAXSNAP][CAP_LEN];
static uint32_t s_snap_t[MAXSNAP];
static uint32_t s_snap_n[MAXSNAP];

static void print_block(const char *tag, uint32_t base, const uint8_t *b) {
    for (uint32_t o = 0; o < CAP_LEN; o += 16) {
        char hex[16 * 3 + 1];
        tohex_fwd(b + o, 16, hex);
        printf("%s %08lx: %s\r\n", tag, (unsigned long)(base + o), hex);
    }
}

static void do_capture(void) {
    uint8_t cur[CAP_LEN];
    int rc = bp_read_fwd(CAP_ADDR, CAP_LEN, s_base);
    printf("CAP baseline rc=%d\r\n", rc);
    print_block("BASELINE", CAP_ADDR, s_base);
    uint8_t *last = s_base;
    int nsnap = 0;
    uint32_t reads = 0, fails = 0;
    uint32_t t0 = time_us_32();
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    uint32_t t_trig = time_us_32() - t0;
    while (time_us_32() - t0 < 4000000u) {
        if (bp_read_fwd(CAP_ADDR, CAP_LEN, cur) != 0) { fails++; continue; }
        reads++;
        if (memcmp(cur + 16, last + 16, CAP_LEN - 16) != 0) {
            if (nsnap < MAXSNAP) {
                memcpy(s_snap[nsnap], cur, CAP_LEN);
                s_snap_t[nsnap] = time_us_32() - t0;
                s_snap_n[nsnap] = reads;
                last = s_snap[nsnap];
                nsnap++;
            } else break;
        }
    }
    printf("CAP done: reads=%lu fails=%lu snaps=%d trigger_call_us=%lu\r\n",
           (unsigned long)reads, (unsigned long)fails, nsnap, (unsigned long)t_trig);
    for (int i = 0; i < nsnap; i++) {
        printf("SNAP %d at t=%lu us (read #%lu)\r\n", i, (unsigned long)s_snap_t[i], (unsigned long)s_snap_n[i]);
        print_block("SNAP", CAP_ADDR, s_snap[i]);
    }
}

static void tohex(const uint8_t *b, long n, char *out) {
    static const char d[] = "0123456789ABCDEF";
    for (long i = 0; i < n; i++) {
        out[i * 3] = d[b[i] >> 4];
        out[i * 3 + 1] = d[b[i] & 15];
        out[i * 3 + 2] = ' ';
    }
    out[n * 3] = 0;
}

static int bp_read(unsigned long addr, uint32_t n, uint8_t *buf) {
    CYW43_THREAD_ENTER
    int rc = cyw43_ll_read_backplane_mem(&cyw43_state.cyw43_ll, BP_BASE + (uint32_t)addr, n, buf);
    CYW43_THREAD_EXIT
    return rc;
}

static void cmd_btrd(const char *args) {
    char *end = NULL;
    unsigned long addr = strtoul(args, &end, 16);
    long len = strtol(end, &end, 10);
    static uint8_t buf[64];
    if (len < 1 || len > (long)sizeof buf) { printf("debug-remote: BTRD usage: <hexaddr> <1..64>\r\n"); return; }
    if (!s_working) { printf("debug-remote: BTRD refused: HCI not WORKING\r\n"); return; }
    int rc = bp_read(addr, (uint32_t)len, buf);
    if (rc != 0) { printf("debug-remote: BTRD %lx rc=%d\r\n", addr, rc); return; }
    char hex[64 * 3 + 1];
    tohex(buf, len, hex);
    printf("debug-remote: BTRD %lx = %s\r\n", addr, hex);
}

static void cmd_btwr(const char *args) {
    char *end = NULL;
    unsigned long addr = strtoul(args, &end, 16);
    while (*end == ' ') end++;
    static uint8_t buf[32];
    size_t nhex = strlen(end);
    bool ok = nhex >= 2 && nhex <= 64 && (nhex % 2) == 0;
    for (size_t i = 0; ok && i < nhex; i++)
        ok = (end[i] >= '0' && end[i] <= '9') || (end[i] >= 'a' && end[i] <= 'f') || (end[i] >= 'A' && end[i] <= 'F');
    if (!ok) { printf("debug-remote: BTWR usage: <hexaddr> <1..32 bytes as hex>\r\n"); return; }
    if (!s_working) { printf("debug-remote: BTWR refused: HCI not WORKING\r\n"); return; }
    uint32_t wl = (uint32_t)(nhex / 2);
    for (uint32_t i = 0; i < wl; i++) {
        char pair[3] = {end[i * 2], end[i * 2 + 1], 0};
        buf[i] = (uint8_t)strtoul(pair, NULL, 16);
    }
    char hex[32 * 3 + 1];
    tohex(buf, wl, hex);
    CYW43_THREAD_ENTER
    int rc = cyw43_ll_write_backplane_mem(&cyw43_state.cyw43_ll, BP_BASE + (uint32_t)addr, wl, buf);
    CYW43_THREAD_EXIT
    printf("debug-remote: BTWR %lx rc=%d wrote %s\r\n", addr, rc, hex);
}

static void cmd_btdump(const char *args) {
    char *end = NULL;
    unsigned long addr = strtoul(args, &end, 16);
    long len = strtol(end, &end, 10);
    static uint8_t buf[64];
    if (len < 1 || len > 4096) { printf("debug-remote: BTDUMP usage: <hexaddr> <1..4096>\r\n"); return; }
    if (!s_working) { printf("debug-remote: BTDUMP refused: HCI not WORKING\r\n"); return; }
    long done = 0;
    while (done < len) {
        long n = len - done;
        if (n > (long)sizeof buf) n = (long)sizeof buf;
        int rc = bp_read(addr + (unsigned long)done, (uint32_t)n, buf);
        if (rc != 0) { printf("debug-remote: BTDUMP error rc=%d at %08lx\r\n", rc, addr + (unsigned long)done); return; }
        for (long o = 0; o < n; o += 16) {
            long m = n - o < 16 ? n - o : 16;
            char hex[16 * 3 + 1];
            tohex(buf + o, m, hex);
            printf("debug-remote: BTDUMP %08lx: %s\r\n", addr + (unsigned long)(done + o), hex);
        }
        done += n;
    }
    printf("debug-remote: BTDUMP done %08lx %ld\r\n", addr, len);
}

static void cmd_mscan(const char *args) {
    char *end = NULL;
    unsigned long addr = strtoul(args, &end, 16);
    unsigned long len = strtoul(end, &end, 16);
    unsigned long val = strtoul(end, &end, 16);
    static uint8_t buf[256];
    unsigned long hits = 0;
    for (unsigned long o = 0; o < len; o += 256 - 4) {
        unsigned long n = len - o < 256 ? len - o : 256;
        if (bp_read(addr + o, (uint32_t)n, buf) != 0) { printf("MSCAN rc err at %08lx\r\n", addr + o); continue; }
        for (unsigned long i = 0; i + 1 < n && i < 252; i++) {
            if ((buf[i] | (buf[i + 1] << 8)) == val && hits < 400) {
                hits++;
                printf("MSCAN %08lx prev=%02x%02x\r\n", addr + o + i, i >= 1 ? buf[i - 1] : 0, i >= 2 ? buf[i - 2] : 0);
            }
        }
    }
    printf("MSCAN done hits=%lu\r\n", hits);
}

#define SNAP_LEN 0x20000u
static uint8_t s_ram[SNAP_LEN];
static void cmd_msnap(bool diff) {
    static uint8_t buf[256];
    unsigned long nd = 0, lines = 0;
    for (uint32_t o = 0; o < SNAP_LEN; o += 256) {
        if (bp_read(0x200000ul + o, 256, buf) != 0) { printf("MSNAP rc err %08lx\r\n", 0x200000ul + o); continue; }
        if (!diff) { memcpy(s_ram + o, buf, 256); continue; }
        for (uint32_t i = 0; i < 256; i += 16) {
            if (memcmp(buf + i, s_ram + o + i, 16) != 0) {
                nd++;
                if (lines < 250) {
                    char a[16 * 3 + 1], b[16 * 3 + 1];
                    tohex(s_ram + o + i, 16, a); tohex(buf + i, 16, b);
                    printf("MDIFF %08lx: %s-> %s\r\n", 0x200000ul + o + i, a, b);
                    lines++;
                }
            }
        }
    }
    printf("MSNAP %s done diffblocks=%lu\r\n", diff ? "diff" : "save", nd);
}

static uint32_t rd(unsigned long a, int n) {
    uint8_t b[4] = {0};
    if (!((a >= 0x200000ul && a <= 0x21fffcul) || (a >= 0x310000ul && a <= 0x32fffcul) || (a >= 0x350000ul && a <= 0x352ffcul))) return 0xDEADBEEF;
    if (bp_read(a, (uint32_t)n, b) != 0) return 0xBADBAD00;
    return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24);
}

static void mwatch_snap(uint32_t t0) {
    uint32_t cnt = rd(0x202330, 1) & 0xff;
    uint32_t base = rd(0x202344, 4);
    uint32_t acl = cnt ? rd(base, 4) : 0;
    printf("W t=%lums cnt=%lu base=%08lx acl1=%08lx", (unsigned long)((time_us_32() - t0) / 1000), (unsigned long)cnt, (unsigned long)base, (unsigned long)acl);
    if (acl) printf(" h=%04lx sco=%08lx A1=%02lx A2=%02lx f26=%02lx", (unsigned long)rd(acl + 0x64, 2), (unsigned long)rd(acl + 0x20, 4),
                    (unsigned long)rd(acl + 0xA1, 1), (unsigned long)rd(acl + 0xA2, 1), (unsigned long)rd(acl + 0x26, 1));
    for (int k = 0; k < 3; k++) {
        unsigned long sb = 0x2066CCul + 0x150ul * k;
        printf(" | S%d fl=%04lx h=%04lx st=%08lx o=%02lx", k, (unsigned long)rd(sb + 0xD0, 2), (unsigned long)rd(sb + 0xD2, 2),
               (unsigned long)rd(sb + 0xE4, 4), (unsigned long)rd(sb + 0xD7, 1));
    }
    uint32_t mask = rd(0x20592C, 4);
    printf(" | mask=%08lx", (unsigned long)mask);
    for (int n = 0; n < 32; n++) if (mask & (1u << n)) printf(" c%d=%02lx", n, (unsigned long)rd(0x20592Cul + 8 + n, 1));
    printf("\r\n");
}

static void cmd_mwatch(const char *args) {
    char *end = NULL;
    unsigned long secs = strtoul(args, &end, 10);
    bool go = strstr(end, "go") != NULL;
    uint32_t t0 = time_us_32();
    mwatch_snap(t0);
    if (go) {
        async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
        printf("W triggered at t=%lums\r\n", (unsigned long)((time_us_32() - t0) / 1000));
    }
    uint32_t next = time_us_32();
    while (time_us_32() - t0 < secs * 1000000u) {
        mwatch_snap(t0);
        next += 1000000u / 2;
        while ((int32_t)(time_us_32() - next) < 0) sleep_ms(10);
    }
    printf("W done\r\n");
}

static uint32_t alive_cb(void *ctx) {
    (void)ctx;
    hci_connection_t *c = hci_connection_for_handle(0x000B);
    printf("ALIVE conn=%p", (void *)c);
    if (c) printf(" state=%d role=%d", (int)c->state, (int)c->role);
    printf(" can_send=%d\r\n", hci_can_send_command_packet_now());
    printf("ALIVE rssi rc=%d\r\n", hci_send_cmd(&hci_read_rssi, 0x000B));
    return 0;
}
static uint32_t alive2_cb(void *ctx) {
    (void)ctx;
    printf("ALIVE2 remote_ver rc=%d\r\n", hci_send_cmd(&hci_read_remote_version_information, 0x000B));
    return 0;
}

static uint32_t lv_cb(void *ctx) {
    int which = (int)(intptr_t)ctx;
    hci_connection_t *c = hci_connection_for_handle(0x000B);
    int r = which ? hci_send_cmd(&hci_read_bd_addr) : hci_send_cmd(&hci_read_local_version_information);
    printf("SEQ t=%lums send %s rc=%d conn=%p can_send_after=%d hci_state=%d\r\n", (unsigned long)((time_us_32() - s_seq_t0) / 1000),
           which ? "BDADDR" : "LOCALVER", r, (void *)c, hci_can_send_command_packet_now(), (int)hci_get_state());
    return 0;
}
static void mark_read(const char *tag) {
    static uint8_t b[0x108];
    if (bp_read(0x204158, 0x108, b) != 0) { printf("MARK %s read fail\r\n", tag); return; }
    int nz = 0;
    for (int i = 0; i < 0x108; i++) nz += b[i] != 0;
    printf("MARK %s 0x204158..0x204260 nonzero=%d\r\n", tag, nz);
    for (int o = 0; o < 0x108; o += 16) {
        char h[16 * 3 + 1]; tohex(b + o, 16, h);
        if (nz) printf("MARK %s %08x: %s\r\n", tag, 0x204158 + o, h);
    }
    uint8_t m[8] = {0};
    bp_read(0x310204, 4, m);
    printf("MARK %s patchram_bitmap@310204=%02x%02x%02x%02x\r\n", tag, m[3], m[2], m[1], m[0]);
    bp_read(0x204460, 8, m);
    printf("MARK %s 204460=%02x %02x %02x %02x %02x %02x %02x %02x\r\n", tag, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7]);
    uint8_t cf[16] = {0};
    bp_read(0x200000, 16, cf);
    char h[16 * 3 + 1]; tohex(cf, 16, h);
    printf("MARK %s 200000: %s\r\n", tag, h);
}
static void cmd_seq(void) {
    mark_read("before");
    s_seq_t0 = time_us_32();
    async_context_execute_sync(cyw43_arch_async_context(), lv_cb, (void *)0);
    sleep_ms(300);
    s_seq_t0 = time_us_32();
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    printf("SEQ triggered\r\n");
    static const uint32_t at[] = {100, 300, 450, 600, 800, 1000, 1500, 2000, 3000, 4000};
    uint32_t pr = 0;
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        while ((time_us_32() - s_seq_t0) / 1000 < at[i]) sleep_ms(5);
        async_context_execute_sync(cyw43_arch_async_context(), lv_cb, (void *)(intptr_t)(i & 1));
        if (at[i] == 800 || at[i] == 3000) { mark_read(at[i] == 800 ? "after_0.8s" : "after_3s"); }
        (void)pr;
    }
    printf("SEQ done\r\n");
}

#define FA 0x2048B0ul
#define FA_LEN 0x50u
#define PB 0x200574ul
#define PB_N 8
typedef struct { uint32_t t; uint8_t a[FA_LEN]; uint32_t fc[PB_N]; uint8_t c[32]; } fsnap_t;
static fsnap_t s_fs[160];
static void cmd_fast(void) {
    static uint8_t pb[PB_N * 0x24];
    uint8_t a[FA_LEN], lasta[FA_LEN], c[32];
    uint32_t fc[PB_N], lastfc[PB_N];
    bp_read(FA, FA_LEN, lasta);
    bp_read(PB, sizeof pb, pb);
    for (int i = 0; i < PB_N; i++) memcpy(&lastfc[i], pb + i * 0x24 + 0x10, 4);
    printf("FAST pre pool dump:\r\n");
    for (unsigned o = 0; o < sizeof pb; o += 36) { char h[36*3+1]; tohex(pb + o, 36, h); printf("FAST desc%u: %s\r\n", o / 36, h); }
    int n = 0; uint32_t reads = 0, last_t = 0;
    uint32_t t0 = time_us_32();
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    while (time_us_32() - t0 < 2000000u) {
        uint32_t t = time_us_32() - t0;
        if (bp_read(FA, FA_LEN, a) != 0) continue;
        if (bp_read(PB, sizeof pb, pb) != 0) continue;
        reads++;
        for (int i = 0; i < PB_N; i++) memcpy(&fc[i], pb + i * 0x24 + 0x10, 4);
        bool chg = memcmp(a, lasta, FA_LEN) != 0 || memcmp(fc, lastfc, sizeof fc) != 0;
        if ((chg || t - last_t > 100000u) && n < 160) {
            bp_read(0x202760, 32, c);
            s_fs[n].t = t; memcpy(s_fs[n].a, a, FA_LEN); memcpy(s_fs[n].fc, fc, sizeof fc); memcpy(s_fs[n].c, c, 32);
            n++; last_t = t;
            memcpy(lasta, a, FA_LEN); memcpy(lastfc, fc, sizeof fc);
        }
    }
    printf("FAST done reads=%lu snaps=%d\r\n", (unsigned long)reads, n);
    for (int i = 0; i < n; i++) {
        char h[FA_LEN * 3 + 1], hc[32 * 3 + 1]; tohex(s_fs[i].a, FA_LEN, h); tohex(s_fs[i].c, 32, hc);
        printf("FS%d t=%luus fc=", i, (unsigned long)s_fs[i].t);
        for (int k = 0; k < PB_N; k++) printf("%lx,", (unsigned long)s_fs[i].fc[k]);
        printf(" A=%s C=%s\r\n", h, hc);
    }
}

static uint32_t bp_rd32(uint32_t a) {
    CYW43_THREAD_ENTER
    uint32_t v = cyw43_ll_read_backplane_reg(&cyw43_state.cyw43_ll, a);
    CYW43_THREAD_EXIT
    return v;
}
static uint32_t bp_rd32x2(uint32_t a) { (void)bp_rd32(a); busy_wait_us(5); return bp_rd32(a); }
static void cmd_bprd(const char *args) {
    uint32_t a = (uint32_t)strtoul(args, NULL, 16);
    printf("BPRD %08lx = %08lx\r\n", (unsigned long)a, (unsigned long)bp_rd32x2(a));
}
static void cmd_bpwr(const char *args) {
    char *end = NULL;
    uint32_t a = (uint32_t)strtoul(args, &end, 16);
    uint32_t v = (uint32_t)strtoul(end, NULL, 16);
    CYW43_THREAD_ENTER
    cyw43_ll_write_backplane_reg(&cyw43_state.cyw43_ll, a, v);
    CYW43_THREAD_EXIT
    printf("BPWR %08lx <- %08lx; readback %08lx\r\n", (unsigned long)a, (unsigned long)v, (unsigned long)bp_rd32(a));
}
#define BPN 5
typedef struct { uint32_t t; uint32_t v[BPN]; uint32_t w; } bpsnap_t;
static bpsnap_t s_bp[700];
static void cmd_bpfast(void) {
    static const uint32_t regs[BPN] = {0x18000000, 0x18000618, 0x1800061c, 0x18000c7c, 0x18000608};
    uint32_t v[BPN], lv[BPN], wd, lwd;
    int n = 0; uint32_t reads = 0, last_t = 0;
    for (int i = 0; i < BPN; i++) lv[i] = v[i] = bp_rd32x2(regs[i]);
    lwd = wd = bp_rd32x2(0x18000634);
    uint32_t t0 = time_us_32();
    s_bp[n].t = 0; memcpy(s_bp[n].v, v, sizeof v); s_bp[n].w = wd; n++;
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    uint32_t t_trig = time_us_32() - t0;
    while (time_us_32() - t0 < 2000000u) {
        uint32_t t = time_us_32() - t0;
        for (int i = 0; i < BPN; i++) v[i] = bp_rd32x2(regs[i]);
        wd = bp_rd32x2(0x18000634);
        reads++;
        bool ch = memcmp(v, lv, sizeof v) != 0;
        bool wch = wd != lwd;
        if (n < 700 && (ch || (wch && t - last_t > 2000u) || t - last_t > 50000u)) {
            s_bp[n].t = t; memcpy(s_bp[n].v, v, sizeof v); s_bp[n].w = wd; n++; last_t = t;
        }
        memcpy(lv, v, sizeof v); lwd = wd;
    }
    printf("BPFAST done iters=%lu samples=%d trigger_call_us=%lu\r\n", (unsigned long)reads, n, (unsigned long)t_trig);
    for (int i = 0; i < n; i++)
        printf("BP t=%luus chipid=%08lx minres=%08lx maxres=%08lx btctrl=%08lx pmustat=%08lx pmuwd=%08lx\r\n", (unsigned long)s_bp[i].t,
               (unsigned long)s_bp[i].v[0], (unsigned long)s_bp[i].v[1], (unsigned long)s_bp[i].v[2], (unsigned long)s_bp[i].v[3], (unsigned long)s_bp[i].v[4], (unsigned long)s_bp[i].w);
}
static void cmd_bpdump(const char *args) {
    char *end = NULL;
    uint32_t a = (uint32_t)strtoul(args, &end, 16);
    uint32_t n = (uint32_t)strtoul(end, NULL, 10);
    for (uint32_t i = 0; i < n; i += 8) {
        printf("BPDUMP %08lx:", (unsigned long)(a + 4 * i));
        for (uint32_t k = i; k < i + 8 && k < n; k++) printf(" %08lx", (unsigned long)bp_rd32x2(a + 4 * k));
        printf("\r\n");
    }
}
static bpsnap_t s_wd[700];
static uint32_t bp_rd32x3(uint32_t a) { (void)bp_rd32(a); busy_wait_us(30); (void)bp_rd32(a); busy_wait_us(30); return bp_rd32(a); }
static void cmd_bpwd(void) {
    uint32_t id, wd, lwd, n = 0, last_t = 0, iters = 0, bad = 0;
    id = bp_rd32x3(0x18000000); lwd = wd = bp_rd32x3(0x18000080);
    uint32_t t0 = time_us_32();
    s_wd[n].t = 0; s_wd[n].v[0] = id; s_wd[n].v[1] = wd; s_wd[n].v[2] = 0; n++;
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    while (time_us_32() - t0 < 2000000u) {
        uint32_t t = time_us_32() - t0;
        wd = bp_rd32x3(0x18000080);
        id = bp_rd32x3(0x18000000); iters++;
        if (id != 0x1545a9af) bad++;
        if (n < 700 && ((id != 0x1545a9af) || (wd != lwd && t - last_t > 500u) || t - last_t > 100000u)) {
            s_wd[n].t = t; s_wd[n].v[0] = id; s_wd[n].v[1] = wd; s_wd[n].v[2] = bad; n++; last_t = t;
        }
        lwd = wd;
    }
    printf("BPWD done iters=%lu samples=%lu badid=%lu\r\n", (unsigned long)iters, (unsigned long)n, (unsigned long)bad);
    for (uint32_t i = 0; i < n; i++) printf("WD t=%luus id=%08lx ccwd=%08lx bad=%lu\r\n", (unsigned long)s_wd[i].t, (unsigned long)s_wd[i].v[0], (unsigned long)s_wd[i].v[1], (unsigned long)s_wd[i].v[2]);
}
static void cmd_bpwrap(void) {
    for (int k = 0; k < 10; k++) {
        uint32_t base = 0x18100000u + (uint32_t)k * 0x1000u;
        uint32_t io = bp_rd32x3(base + 0x408), rs = bp_rd32x3(base + 0x800);
        printf("WRAP %08lx ioctrl=%08lx resetctrl=%08lx\r\n", (unsigned long)base, (unsigned long)io, (unsigned long)rs);
    }
}
typedef struct { uint32_t t, rs, io, id, bad; } btsnap_t;
static btsnap_t s_bt[700];
static void cmd_bpbt(void) {
    uint32_t rs, io, id, lrs, lio, n = 0, iters = 0, bad = 0, last_t = 0;
    lrs = rs = bp_rd32x3(0x18106800); lio = io = bp_rd32x3(0x18106408); id = bp_rd32x3(0x18000000);
    uint32_t t0 = time_us_32();
    s_bt[n++] = (btsnap_t){0, rs, io, id, 0};
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    while (time_us_32() - t0 < 2000000u) {
        uint32_t t = time_us_32() - t0;
        rs = bp_rd32x3(0x18106800); io = bp_rd32x3(0x18106408); id = bp_rd32x3(0x18000000); iters++;
        if (id != 0x1545a9af) bad++;
        if (n < 700 && (rs != lrs || io != lio || id != 0x1545a9af || t - last_t > 100000u)) {
            s_bt[n++] = (btsnap_t){t, rs, io, id, bad}; last_t = t;
        }
        lrs = rs; lio = io;
    }
    printf("BPBT done iters=%lu samples=%lu badid=%lu\r\n", (unsigned long)iters, (unsigned long)n, (unsigned long)bad);
    for (uint32_t i = 0; i < n; i++) printf("BT t=%luus resetctrl=%08lx ioctrl=%08lx id=%08lx bad=%lu\r\n", (unsigned long)s_bt[i].t, (unsigned long)s_bt[i].rs, (unsigned long)s_bt[i].io, (unsigned long)s_bt[i].id, (unsigned long)s_bt[i].bad);
}
typedef struct { uint32_t t, a, b, c; } rssnap_t;
static rssnap_t s_rs[700];
static void cmd_rst(void) {
    uint32_t a, b, c, la, lb, lc, n = 0, iters = 0, last_t = 0;
    la = a = rd(0x310204, 4); lb = b = rd(0x202770, 4); lc = c = rd(0x204460, 4);
    uint32_t t0 = time_us_32();
    s_rs[n++] = (rssnap_t){0, a, b, c};
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    printf("RST triggered at +%luus\r\n", (unsigned long)(time_us_32() - t0));
    while (time_us_32() - t0 < 2000000u) {
        uint32_t t = time_us_32() - t0;
        a = rd(0x310204, 4); b = rd(0x202770, 4); c = rd(0x204460, 4); iters++;
        bool bch = b != lb && (b < lb || t - last_t > 20000u);
        if (n < 700 && (a != la || c != lc || bch || t - last_t > 100000u)) { s_rs[n++] = (rssnap_t){t, a, b, c}; last_t = t; }
        la = a; lb = b; lc = c;
    }
    printf("RST done iters=%lu samples=%lu\r\n", (unsigned long)iters, (unsigned long)n);
    for (uint32_t i = 0; i < n; i++) printf("RS t=%luus bitmap=%08lx cnt770=%08lx w460=%08lx\r\n", (unsigned long)s_rs[i].t, (unsigned long)s_rs[i].a, (unsigned long)s_rs[i].b, (unsigned long)s_rs[i].c);
}
static void cmd_wdp(void) {
    uint32_t a, b, c, la, lb, lc, n = 0, iters = 0, last_t = 0;
    la = a = rd(0x329000, 4); lb = b = rd(0x329008, 4); lc = c = rd(0x310204, 4);
    uint32_t t0 = time_us_32();
    s_rs[n++] = (rssnap_t){0, a, b, c};
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    while (time_us_32() - t0 < 500000u) {
        uint32_t t = time_us_32() - t0;
        a = rd(0x329000, 4); b = rd(0x329008, 4); c = rd(0x310204, 4); iters++;
        if (n < 700 && (a != la || b != lb || c != lc)) { s_rs[n++] = (rssnap_t){t, a, b, c}; }
        la = a; lb = b; lc = c;
    }
    printf("WDP done iters=%lu samples=%lu\r\n", (unsigned long)iters, (unsigned long)n);
    for (uint32_t i = 0; i < n; i++) printf("WP t=%luus wd0=%08lx wd8=%08lx bitmap=%08lx\r\n", (unsigned long)s_rs[i].t, (unsigned long)s_rs[i].a, (unsigned long)s_rs[i].b, (unsigned long)s_rs[i].c);
}
typedef struct { uint32_t t, bm, door, lmp, fl, st; uint8_t blk[32]; } spy_t;
static spy_t s_spy[500];
static void cmd_spy(void) {
    spy_t cur, last; uint32_t n = 0, iters = 0, last_dt = 0;
    uint32_t dv[16], dn[16], dt0[16], nd = 0;
    uint32_t t0;
    bp_read(0x2066CC, 32, last.blk);
    last.bm = rd(0x310204, 4); last.door = rd(0x318D00, 4); last.lmp = rd(0x20592C, 4); last.fl = rd(0x20679C, 4); last.st = rd(0x2067B0, 4);
    t0 = time_us_32(); last.t = 0; s_spy[n++] = last;
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    while (time_us_32() - t0 < 500000u) {
        cur.t = time_us_32() - t0;
        cur.bm = rd(0x310204, 4); cur.door = rd(0x318D00, 4); cur.lmp = rd(0x20592C, 4); cur.fl = rd(0x20679C, 4); cur.st = rd(0x2067B0, 4);
        bp_read(0x2066CC, 32, cur.blk); iters++;
        bool found = false;
        for (uint32_t i = 0; i < nd; i++) if (dv[i] == cur.door) { dn[i]++; found = true; break; }
        if (!found && nd < 16) { dv[nd] = cur.door; dn[nd] = 1; dt0[nd] = cur.t; nd++; }
        bool ch = cur.bm != last.bm || cur.lmp != last.lmp || cur.fl != last.fl || cur.st != last.st || memcmp(cur.blk, last.blk, 32) != 0;
        bool dch = cur.door != last.door && cur.t - last_dt > 1000u;
        if (n < 500 && (ch || dch)) { s_spy[n++] = cur; last_dt = cur.t; }
        last = cur;
    }
    printf("SPY done iters=%lu samples=%lu\r\n", (unsigned long)iters, (unsigned long)n);
    for (uint32_t i = 0; i < nd; i++) printf("SPY door value %08lx first t=%luus count=%lu\r\n", (unsigned long)dv[i], (unsigned long)dt0[i], (unsigned long)dn[i]);
    for (uint32_t i = 0; i < n; i++) {
        char h[32 * 3 + 1]; tohex(s_spy[i].blk, 32, h);
        printf("SP t=%luus bm=%08lx door=%08lx lmp=%08lx fl=%08lx st=%08lx blk=%s\r\n", (unsigned long)s_spy[i].t, (unsigned long)s_spy[i].bm, (unsigned long)s_spy[i].door, (unsigned long)s_spy[i].lmp, (unsigned long)s_spy[i].fl, (unsigned long)s_spy[i].st, h);
    }
}
static uint32_t rd3(unsigned long a) { (void)rd(a, 4); busy_wait_us(30); (void)rd(a, 4); busy_wait_us(30); return rd(a, 4); }
typedef struct { uint32_t t, r4, rc, sh, bm; } isr_t;
static isr_t s_isr[600];
static void cmd_isrp(void) {
    isr_t cur, last; uint32_t n = 0, iters = 0, last_t = 0;
    last.r4 = rd3(0x314004); last.rc = rd3(0x31400C); last.sh = rd3(0x202748); last.bm = rd3(0x310204);
    last.t = 0;
    printf("ISRP baseline 314004=%08lx 31400c=%08lx 202748=%08lx bitmap=%08lx\r\n", (unsigned long)last.r4, (unsigned long)last.rc, (unsigned long)last.sh, (unsigned long)last.bm);
    uint32_t t0 = time_us_32();
    s_isr[n++] = last;
    async_context_execute_sync(cyw43_arch_async_context(), trigger_sco_in_btstack, NULL);
    while (time_us_32() - t0 < 500000u) {
        cur.t = time_us_32() - t0;
        cur.r4 = rd3(0x314004); cur.rc = rd3(0x31400C); cur.sh = rd3(0x202748); cur.bm = rd3(0x310204); iters++;
        bool ch = cur.r4 != last.r4 || cur.rc != last.rc || cur.sh != last.sh || cur.bm != last.bm;
        if (n < 600 && (ch || cur.t - last_t > 50000u)) { s_isr[n++] = cur; last_t = cur.t; }
        last = cur;
    }
    printf("ISRP done iters=%lu samples=%lu\r\n", (unsigned long)iters, (unsigned long)n);
    for (uint32_t i = 0; i < n; i++) printf("IS t=%luus r4=%08lx rc=%08lx sh=%08lx bm=%08lx\r\n", (unsigned long)s_isr[i].t, (unsigned long)s_isr[i].r4, (unsigned long)s_isr[i].rc, (unsigned long)s_isr[i].sh, (unsigned long)s_isr[i].bm);
}
static void cmd_bpid(void) {
    for (int i = 0; i < 20; i++) printf("BPID %d %08lx\r\n", i, (unsigned long)bp_rd32x2(0x18000000));
}

static void cmd_bpt(void) {
    static const uint32_t regs[BPN] = {0x18000080, 0x18000634, 0x18000618, 0x1800061c, 0x18000c7c};
    for (int r = 0; r < 3; r++) {
        for (int i = 0; i < BPN; i++) { uint32_t a = bp_rd32(regs[i]), b = bp_rd32(regs[i]); printf("BPT r%d %08lx: %08lx %08lx\r\n", r, (unsigned long)regs[i], (unsigned long)a, (unsigned long)b); }
    }
}

static const hci_cmd_t s_vsc_i2spcm = { 0xFC6D, "1111" };
static uint32_t send_vsc_cb(void *ctx) {
    int which = (int)(intptr_t)ctx;
    int r = which == 0 ? hci_send_cmd(&s_vsc_i2spcm, 0, 0, 0, 0) : hci_send_cmd(&s_vsc_sco_pcm, 1, 2, 0, 0, 0);
    printf("SCOCFG send %s rc=%d\r\n", which == 0 ? "FC6D" : "FC1C", r);
    return 0;
}
static bool scocfg_vsc(int which, uint16_t op) {
    s_vsc_status = -1;
    async_context_execute_sync(cyw43_arch_async_context(), send_vsc_cb, (void *)(intptr_t)which);
    for (int i = 0; i < 200 && s_vsc_status < 0; i++) sleep_ms(10);
    printf("SCOCFG %04x status=%d op=%04x\r\n", op, s_vsc_status, s_vsc_op);
    return s_vsc_status == 0 && s_vsc_op == op;
}
static const hci_cmd_t s_wr_loopback = { 0x1802, "1" };
static uint32_t loop_cb(void *ctx) {
    int r = hci_send_cmd(&s_wr_loopback, (int)(intptr_t)ctx);
    printf("LOOPA send rc=%d\r\n", r);
    return 0;
}
static void cmd_loopa(int mode) {
    s_vsc_status = -1;
    uint32_t t0 = time_us_32();
    async_context_execute_sync(cyw43_arch_async_context(), loop_cb, (void *)(intptr_t)mode);
    for (int i = 0; i < 100 && s_vsc_status < 0; i++) sleep_ms(10);
    printf("LOOPA 1802 status=%d op=%04x t=%luus\r\n", s_vsc_status, s_vsc_op, (unsigned long)(time_us_32() - t0));
    int reset_at = -1;
    uint32_t bm = 0;
    for (int i = 0; i < 50; i++) {
        bm = rd(0x310204, 4);
        if (bm == 0 && reset_at < 0) reset_at = (int)((time_us_32() - t0) / 1000);
        sleep_ms(20);
    }
    printf("LOOPA result %s reset_at_ms=%d final_bitmap=%08lx\r\n", reset_at >= 0 ? "RESET" : "ALIVE", reset_at, (unsigned long)bm);
}
static void cmd_probe(void) {
    static const unsigned long addrs[] = {0x350034, 0x350038, 0x350094, 0x320094, 0x3200B8, 0x320078, 0x35101C, 0x351030, 0x351094, 0x352108, 0x204498, 0x203895, 0x20266E};
    for (unsigned i = 0; i < sizeof addrs / sizeof addrs[0]; i++) {
        printf("PROBE reading %06lx ...\r\n", addrs[i]);
        uint32_t v = rd3(addrs[i]);
        uint32_t bm = rd3(0x310204);
        printf("PROBE %06lx = %08lx (b0=%02lx) bitmap=%08lx %s\r\n", addrs[i], (unsigned long)v, (unsigned long)(v & 0xff), (unsigned long)bm, bm == 0x000ffffe ? "ALIVE" : "NOT-ALIVE");
    }
    printf("PROBE done\r\n");
}
static const hci_cmd_t s_wr_scan = { 0x0C1A, "1" };
static uint32_t gen_cb(void *ctx) {
    int w = (int)(intptr_t)ctx;
    int r = w == 0 ? hci_send_cmd(&s_wr_scan, 0) : w == 1 ? hci_send_cmd(&s_vsc_sco_pcm, 1, 2, 0, 0, 0) : hci_send_cmd(&s_wr_loopback, 1);
    printf("LOOP send w=%d rc=%d\r\n", w, r);
    return 0;
}
static bool loop_step(int w, uint16_t op) {
    s_vsc_status = -1; s_vsc_op = 0;
    async_context_execute_sync(cyw43_arch_async_context(), gen_cb, (void *)(intptr_t)w);
    for (int i = 0; i < 100 && s_vsc_status < 0; i++) sleep_ms(10);
    printf("LOOP %04x status=%d (op seen %04x)\r\n", op, s_vsc_status, s_vsc_op);
    return s_vsc_status == 0 && s_vsc_op == op;
}
static void cmd_loopn(bool routing) {
    if (!loop_step(0, 0x0C1A)) { printf("LOOP ABORT scan\r\n"); return; }
    if (routing && !loop_step(1, 0xFC1C)) { printf("LOOP ABORT fc1c\r\n"); return; }
    uint32_t t0 = time_us_32();
    s_vsc_status = -1; s_vsc_op = 0;
    async_context_execute_sync(cyw43_arch_async_context(), gen_cb, (void *)(intptr_t)2);
    int reset_at = -1; uint32_t bm = 0;
    for (int i = 0; i < 400; i++) {
        bm = rd(0x310204, 4);
        if (bm == 0 && reset_at < 0) reset_at = (int)((time_us_32() - t0) / 1000);
        sleep_ms(i < 150 ? 2 : 20);
        if (time_us_32() - t0 > 1500000u) break;
    }
    printf("LOOP 1802 status=%d (op seen %04x)\r\n", s_vsc_status, s_vsc_op);
    printf("LOOP result %s first_zero_ms=%d final_bitmap=%08lx\r\n", reset_at >= 0 ? "RESET" : "ALIVE", reset_at, (unsigned long)bm);
}
static void cmd_loopb(const char *args) {
    unsigned long sa = strtoul(args, NULL, 16);
    uint32_t t0 = time_us_32();
    s_vsc_status = -1; s_vsc_op = 0;
    async_context_execute_sync(cyw43_arch_async_context(), gen_cb, (void *)(intptr_t)2);
    for (int i = 0; i < 100 && s_vsc_status < 0; i++) sleep_ms(2);
    printf("LOOPB 1802 status=%d (op %04x) t=%luus\r\n", s_vsc_status, s_vsc_op, (unsigned long)(time_us_32() - t0));
    sleep_ms(200);
    uint32_t bm = rd(0x310204, 4);
    if (bm != 0 && sa) {
        uint8_t b[4];
        bp_read(sa, 4, b);
        printf("LOOPB state word before restore %02x%02x%02x%02x\r\n", b[3], b[2], b[1], b[0]);
        b[0] = 0x09;
        CYW43_THREAD_ENTER
        int rc = cyw43_ll_write_backplane_mem(&cyw43_state.cyw43_ll, BP_BASE + (uint32_t)sa, 4, b);
        CYW43_THREAD_EXIT
        printf("LOOPB restored state byte rc=%d at +%lums\r\n", rc, (unsigned long)((time_us_32() - t0) / 1000));
    } else printf("LOOPB core already reset at 200ms (bitmap=%08lx), skip restore\r\n", (unsigned long)bm);
    int reset_at = -1;
    for (int i = 0; i < 50; i++) {
        bm = rd(0x310204, 4);
        if (bm == 0 && reset_at < 0) reset_at = (int)((time_us_32() - t0) / 1000);
        sleep_ms(20);
    }
    printf("LOOPB result %s first_zero_ms=%d final_bitmap=%08lx\r\n", reset_at >= 0 ? "RESET" : "ALIVE", reset_at, (unsigned long)bm);
}
static void cmd_fixon(void) {
    cyw43439_sco_fix_result_t r;
    CYW43_THREAD_ENTER
    r = cyw43439_bt_sco_fix_apply_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT);
    CYW43_THREAD_EXIT
    printf("FIXON result=%d (%s)\r\n", (int)r, r == 0 ? "OK" : r == -1 ? "SIGNATURE" : r == -2 ? "SLOT_BUSY" : r == -3 ? "VERIFY" : "?");
}
static hci_cmd_t s_vscs_cmd;
static uint8_t s_vscs_p[5]; static int s_vscs_n;
static uint32_t vscs_cb(void *ctx) {
    (void)ctx;
    int r = -1;
    switch (s_vscs_n) {
    case 0: r = hci_send_cmd(&s_vscs_cmd); break;
    case 1: r = hci_send_cmd(&s_vscs_cmd, s_vscs_p[0]); break;
    case 2: r = hci_send_cmd(&s_vscs_cmd, s_vscs_p[0], s_vscs_p[1]); break;
    case 4: r = hci_send_cmd(&s_vscs_cmd, s_vscs_p[0], s_vscs_p[1], s_vscs_p[2], s_vscs_p[3]); break;
    case 5: r = hci_send_cmd(&s_vscs_cmd, s_vscs_p[0], s_vscs_p[1], s_vscs_p[2], s_vscs_p[3], s_vscs_p[4]); break;
    }
    printf("VSCS send rc=%d\r\n", r);
    return 0;
}
// VSCS <opcode hex> <nparams 1|2|4|5> <p0> <p1> ... (hex bytes); formats are all-uint8
static void cmd_vscs(const char *args) {
    static const char *fmts[] = {"", "1", "11", "", "1111", "11111"};
    char *e = NULL;
    unsigned long op = strtoul(args, &e, 16);
    int n = (int)strtol(e, &e, 10);
    if (n < 0 || n > 5 || n == 3) { printf("VSCS usage\r\n"); return; }
    for (int i = 0; i < n; i++) s_vscs_p[i] = (uint8_t)strtoul(e, &e, 16);
    s_vscs_n = n; s_vscs_cmd.opcode = (uint16_t)op; s_vscs_cmd.format = fmts[n];
    s_vsc_status = -1;
    async_context_execute_sync(cyw43_arch_async_context(), vscs_cb, NULL);
    for (int i = 0; i < 200 && s_vsc_status < 0; i++) sleep_ms(10);
    printf("VSCS op=%04lx status=%d\r\n", op, s_vsc_status);
}
static uint32_t live_cb(void *ctx) {
    (void)ctx;
    int r = hci_send_cmd(&hci_read_local_version_information);
    printf("LIVE send rc=%d\r\n", r);
    return 0;
}
// LIVE: benign Read_Local_Version_Information; report whether a Command_Complete returns within 1 s
static void cmd_live(void) {
    s_live_got = 0; s_live_wait = 1;
    uint32_t t0 = time_us_32();
    async_context_execute_sync(cyw43_arch_async_context(), live_cb, NULL);
    for (int i = 0; i < 100 && !s_live_got; i++) sleep_ms(10);
    printf("LIVE %s t=%lums\r\n", s_live_got ? "ANSWERED" : "NO-ANSWER(timeout 1s)", (unsigned long)((time_us_32() - t0) / 1000));
    s_live_wait = 0;
}
// SCOTX <len> <count>: push raw HCI SCO data frames (handle 1) straight to the cyw43 HCI transport
// (bypasses btstack connection tracking). Payload: byte0 = frame index, rest = ramp.
static uint8_t s_txbuf[4 + 3 + 255];
static int s_tx_len, s_tx_frame, s_tx_rc;
static uint32_t scotx_cb(void *ctx) {
    (void)ctx;
    uint8_t *p = s_txbuf + 4;
    uint16_t hh = (s_sco != 0xffff && s_sco != 0) ? s_sco : 1; p[0] = hh & 0xff; p[1] = (hh >> 8) & 0x0f; p[2] = (uint8_t)s_tx_len;
    p[3] = (uint8_t)s_tx_frame;
    for (int i = 1; i < s_tx_len; i++) p[3 + i] = (uint8_t)i;
    s_tx_rc = hci_transport_cyw43_instance()->send_packet(HCI_SCO_DATA_PACKET, p, 3 + s_tx_len);
    return 0;
}
static void cmd_scotx(const char *args) {
    char *e = NULL;
    int len = (int)strtol(args, &e, 10), cnt = (int)strtol(e, &e, 10);
    if (len < 1 || len > 255 || cnt < 1 || cnt > 64) { printf("SCOTX usage <len 1..255> <count 1..64>\r\n"); return; }
    uint32_t before = s_sco_pkts;
    s_tx_len = len;
    for (int f = 0; f < cnt; f++) {
        s_tx_frame = f;
        async_context_execute_sync(cyw43_arch_async_context(), scotx_cb, NULL);
        printf("SCOTX frame %d rc=%d\r\n", f, s_tx_rc);
        sleep_ms(30);
    }
    sleep_ms(300);
    printf("SCOTX done sent=%d rx_delta=%lu\r\n", cnt, (unsigned long)(s_sco_pkts - before));
}

// ---- E2E commands ----
static bool s_audio_wide;
static uint32_t audio_open_cb(void *ctx) {
    (void)ctx;
    static const uint8_t wide[] = {HFP_CODEC_CVSD, HFP_CODEC_MSBC};
    static const uint8_t narrow[] = {HFP_CODEC_CVSD};
    hfp_ag_init_codecs(s_audio_wide ? 2 : 1, s_audio_wide ? wide : narrow);
    hfp_connection_t *c = get_hfp_connection_context_for_acl_handle(s_acl, HFP_ROLE_AG);
    if (c && c->codecs_state != HFP_CODECS_IDLE && c->remote_codecs_nr > 0) c->codecs_state = HFP_CODECS_RECEIVED_LIST;
    uint8_t st = hfp_ag_establish_audio_connection(s_acl);
    printf("AUDIO establish (%s) status=0x%02x\r\n", s_audio_wide ? "mSBC pref" : "CVSD only", st);
    return 0;
}
static uint32_t audio_close_cb(void *ctx) { (void)ctx; printf("AUDIO release rc=0x%02x\r\n", hfp_ag_release_audio_connection(s_acl)); return 0; }
static void cmd_audio(const char *args) {
    if (!s_slc_up) { printf("AUDIO: SLC not up\r\n"); return; }
    s_audio_wide = strstr(args, "msbc") != NULL;
    s_ev_audio_est = s_ev_audio_fail = false;
    async_context_execute_sync(cyw43_arch_async_context(), audio_open_cb, NULL);
    for (int i = 0; i < 100 && !s_ev_audio_est && !s_ev_audio_fail; i++) sleep_ms(100);
    printf("AUDIO result up=%d codec=%d fail=%d\r\n", (int)s_audio_up, s_audio_codec, (int)s_ev_audio_fail);
}
// REC <ms>: capture SCO RX payload for <ms> into RAM, report stats (RECDUMP prints it)
static void cmd_rec(const char *args) {
    int ms = atoi(args);
    if (ms < 100 || ms > 12000) { printf("REC usage <100..12000 ms>\r\n"); return; }
    s_rec_n = 0; s_rec_pkts = s_rec_bad = s_rec_nz = 0; s_tx_pkts = s_tx_err = 0; s_sco_pkts = 0;
    s_rec_on = true;
    sleep_ms(ms);
    s_rec_on = false;
    printf("REC done bytes=%lu pkts=%lu bad=%lu nonzero=%lu audio_up=%d tx_pkts=%lu tx_err=%lu\r\n",
           (unsigned long)s_rec_n, (unsigned long)s_rec_pkts, (unsigned long)s_rec_bad, (unsigned long)s_rec_nz,
           (int)s_audio_up, (unsigned long)s_tx_pkts, (unsigned long)s_tx_err);
}
static void cmd_recdump(void) {
    printf("RECDUMP begin bytes=%lu codec=%d\r\n", (unsigned long)s_rec_n, s_audio_codec);
    for (uint32_t o = 0; o < s_rec_n; o += 48) {
        uint32_t n = s_rec_n - o < 48 ? s_rec_n - o : 48;
        char hx[48 * 2 + 1];
        static const char d[] = "0123456789abcdef";
        for (uint32_t i = 0; i < n; i++) { hx[i * 2] = d[s_rec[o + i] >> 4]; hx[i * 2 + 1] = d[s_rec[o + i] & 15]; }
        hx[n * 2] = 0;
        printf("RD %06lx %s\r\n", (unsigned long)o, hx);
        if ((o / 48) % 16 == 15) sleep_ms(8);
    }
    printf("RECDUMP end\r\n");
}
static uint32_t acl_disc_cb(void *ctx) { (void)ctx; gap_disconnect(s_acl); return 0; }

// SMP <hexaddr> <len<=128> <ms>: poll a BT-core RAM window as fast as possible; print one line per change (t_us, first/last changed byte)
static void cmd_smp(const char *args) {
    char *e = NULL;
    unsigned long addr = strtoul(args, &e, 16);
    int len = (int)strtol(e, &e, 10), ms = (int)strtol(e, &e, 10);
    if (len < 4 || len > 128 || ms < 1 || ms > 2000) { printf("SMP usage <hexaddr> <4..128> <1..2000ms>\r\n"); return; }
    static uint8_t a[128], b[128];
    static uint32_t tt[256]; static uint8_t f0[256], f1[256];
    int n = 0;
    uint32_t t0 = time_us_32(), reads = 0;
    if (bp_read(addr, len, a) != 0) { printf("SMP read fail\r\n"); return; }
    while ((time_us_32() - t0) < (uint32_t)ms * 1000u && n < 256) {
        if (bp_read(addr, len, b) != 0) continue;
        reads++;
        int lo = -1, hi = -1;
        for (int i = 0; i < len; i++) if (a[i] != b[i]) { if (lo < 0) lo = i; hi = i; }
        if (lo >= 0) { tt[n] = time_us_32() - t0; f0[n] = (uint8_t)lo; f1[n] = (uint8_t)hi; n++; memcpy(a, b, len); }
    }
    printf("SMP reads=%lu changes=%d\r\n", (unsigned long)reads, n);
    for (int i = 0; i < n; i++) printf("SMPC %lu %u %u\r\n", (unsigned long)tt[i], f0[i], f1[i]);
    printf("SMP done\r\n");
}

// TAP <ms>: PROOF-OF-LIFE mic capture straight from controller RAM (the decoded 120-byte/7.5 ms PCM frame
// at BT-core 0x2186B0), polled over the backplane. Not a product path: shows the headset mic audio reaches the chip.
static void cmd_tap(const char *args) {
    int ms = atoi(args);
    if (ms < 100 || ms > 12000) { printf("TAP usage <100..12000 ms>\r\n"); return; }
    static uint8_t prev[120], cur[120], again[120];
    s_rec_n = 0;
    uint32_t frames = 0, torn = 0, reads = 0;
    bp_read(0x217AEC, 120, prev);
    uint32_t t0 = time_us_32();
    while ((time_us_32() - t0) < (uint32_t)ms * 1000u && s_rec_n + 120 <= REC_MAX) {
        if (bp_read(0x217AEC, 120, cur) != 0) continue;
        reads++;
        { int nd = 0; for (int i = 0; i < 120; i++) nd += cur[i] != prev[i]; if (nd < 60) continue; }  // partial rewrites are not new frames
        if (bp_read(0x217AEC, 120, again) != 0) continue;
        if (memcmp(cur, again, 120) != 0) { torn++; continue; }   // still being written
        memcpy(s_rec + s_rec_n, again, 120); s_rec_n += 120; frames++;
        memcpy(prev, again, 120);
    }
    printf("TAP done frames=%lu expected=%lu torn=%lu reads=%lu bytes=%lu\r\n", (unsigned long)frames,
           (unsigned long)(ms * 2 / 15), (unsigned long)torn, (unsigned long)reads, (unsigned long)s_rec_n);
}
static void dispatch(const char *line);
static void dispatch(const char *line) {
    if (strncmp(line, "AUDIO ", 6) == 0 || strcmp(line, "AUDIO") == 0) { cmd_audio(line + (line[5] ? 6 : 5)); return; }
    if (strcmp(line, "AUDIOOFF") == 0) { async_context_execute_sync(cyw43_arch_async_context(), audio_close_cb, NULL); return; }
    if (strncmp(line, "REC ", 4) == 0) { cmd_rec(line + 4); return; }
    if (strcmp(line, "RECDUMP") == 0) { cmd_recdump(); return; }
    if (strncmp(line, "TXTONE ", 7) == 0) { s_tx_tone = atoi(line + 7) != 0; printf("TXTONE %d\r\n", (int)s_tx_tone); return; }
    if (strncmp(line, "TXEN ", 5) == 0) { s_tx_en = atoi(line + 5) != 0; printf("TXEN %d\r\n", (int)s_tx_en); if (s_tx_en) async_context_execute_sync(cyw43_arch_async_context(), kick_cb, NULL); return; }
    if (strcmp(line, "APPLY") == 0) { async_context_execute_sync(cyw43_arch_async_context(), apply_cb, NULL); printf("APPLY rc=%d\r\n", s_apply_rc); return; }
    if (strcmp(line, "PSTAT") == 0) { async_context_execute_sync(cyw43_arch_async_context(), pstat_cb, NULL); printf("PSTAT active=%d tx_overflow=%lu tx_underrun=%lu mic_skipped=%lu mic_alloc_fail=%lu\r\n", (int)s_pst.active, (unsigned long)s_pst.tx_overflow, (unsigned long)s_pst.tx_underrun, (unsigned long)s_pst.mic_skipped, (unsigned long)s_pst.mic_alloc_fail); return; }
    if (strcmp(line, "MSTAT") == 0) { printf("MSTAT good=%d zero=%d bad=%d pcm=%lu peak=%d enc_short=%lu\r\n", s_sbc_ctx.good_frames_nr, s_sbc_ctx.zero_frames_nr, s_sbc_ctx.bad_frames_nr, (unsigned long)s_ms_pcm, s_ms_peak, (unsigned long)s_ms_enc_short); return; }
    if (strcmp(line, "STAT") == 0) { printf("STAT slc=%d audio=%d sco=0x%04x codec=%d rx_pkts=%lu tx_pkts=%lu tx_err=%lu working=%d cs=%lu ncp=%lu\r\n", (int)s_slc_up, (int)s_audio_up, s_sco, s_audio_codec, (unsigned long)s_sco_pkts, (unsigned long)s_tx_pkts, (unsigned long)s_tx_err, (int)s_working, (unsigned long)s_cs_events, (unsigned long)s_ncp_total); return; }
    if (strncmp(line, "TAP ", 4) == 0) { cmd_tap(line + 4); return; }
    if (strncmp(line, "SMP ", 4) == 0) { cmd_smp(line + 4); return; }
    if (strcmp(line, "ACLDOWN") == 0) { async_context_execute_sync(cyw43_arch_async_context(), acl_disc_cb, NULL); return; }
    if (strncmp(line, "SCOTX ", 6) == 0) { cmd_scotx(line + 6); return; }
    if (strcmp(line, "LIVE") == 0) { cmd_live(); return; }
    if (strncmp(line, "VSCS ", 5) == 0) { cmd_vscs(line + 5); return; }
    if (strcmp(line, "FIXON") == 0) { cmd_fixon(); return; }
    if (strcmp(line, "SCANOFF") == 0) { loop_step(0, 0x0C1A); return; }
    if (strncmp(line, "LOOPB ", 6) == 0) { cmd_loopb(line + 6); return; }
    if (strcmp(line, "LOOPA2") == 0) { cmd_loopn(false); return; }
    if (strcmp(line, "LOOPA3") == 0) { cmd_loopn(true); return; }
    if (strcmp(line, "PROBE") == 0) { cmd_probe(); return; }
    if (strcmp(line, "LOOPA") == 0) { cmd_loopa(1); return; }
    if (strcmp(line, "LOOPOFF") == 0) { cmd_loopa(0); return; }
    if (strcmp(line, "SCOCFG") == 0) {
        if (!s_slc_up) { printf("SLC not up\r\n"); return; }
        if (!scocfg_vsc(0, 0xFC6D)) { printf("SCOCFG ABORT FC6D\r\n"); return; }
        if (!scocfg_vsc(1, 0xFC1C)) { printf("SCOCFG ABORT FC1C\r\n"); return; }
        do_capture();
        return;
    }
    if (strncmp(line, "BPDUMP ", 7) == 0) { cmd_bpdump(line + 7); return; }
    if (strcmp(line, "BPWRAP") == 0) { cmd_bpwrap(); return; }
    if (strcmp(line, "WDP") == 0) { cmd_wdp(); return; }
    if (strcmp(line, "ISRP") == 0) { cmd_isrp(); return; }
    if (strcmp(line, "SPY") == 0) { cmd_spy(); return; }
    if (strcmp(line, "RST") == 0) { cmd_rst(); return; }
    if (strcmp(line, "BPBT") == 0) { cmd_bpbt(); return; }
    if (strcmp(line, "BPWD") == 0) { cmd_bpwd(); return; }
    if (strcmp(line, "BPID") == 0) { cmd_bpid(); return; }
    if (strcmp(line, "BPT") == 0) { cmd_bpt(); return; }
    if (strncmp(line, "BPRD ", 5) == 0) { cmd_bprd(line + 5); return; }
    if (strncmp(line, "BPWR ", 5) == 0) { cmd_bpwr(line + 5); return; }
    if (strcmp(line, "BPFAST") == 0) { cmd_bpfast(); return; }
    if (strcmp(line, "RESET") == 0) { printf("RESET: watchdog reboot\r\n"); sleep_ms(50); watchdog_reboot(0, 0, 10); while (1) {} }
    if (strcmp(line, "FAST") == 0) { cmd_fast(); return; }
    if (strcmp(line, "SEQ") == 0) { cmd_seq(); return; }
    if (strcmp(line, "ALIVE") == 0) { async_context_execute_sync(cyw43_arch_async_context(), alive_cb, NULL); return; }
    if (strcmp(line, "ALIVE2") == 0) { async_context_execute_sync(cyw43_arch_async_context(), alive2_cb, NULL); return; }
    if (strncmp(line, "MWATCH ", 7) == 0) { cmd_mwatch(line + 7); return; }
    if (strcmp(line, "MSNAP") == 0) { cmd_msnap(false); return; }
    if (strcmp(line, "MDIFF") == 0) { cmd_msnap(true); return; }
    if (strncmp(line, "MSCAN ", 6) == 0) { cmd_mscan(line + 6); return; }
    if (strncmp(line, "BTRD ", 5) == 0) cmd_btrd(line + 5);
    else if (strncmp(line, "BTWR ", 5) == 0) cmd_btwr(line + 5);
    else if (strncmp(line, "BTDUMP ", 7) == 0) cmd_btdump(line + 7);
    else if (strcmp(line, "INQ") == 0) { CYW43_THREAD_ENTER do_inquiry(); CYW43_THREAD_EXIT }
    else if (strncmp(line, "SLC", 3) == 0) { if (line[3] == ' ') { sscanf_bd_addr(line + 4, s_xm3); s_xm3_found = true; } if (s_xm3_found) { CYW43_THREAD_ENTER do_slc(); CYW43_THREAD_EXIT } else printf("no addr\r\n"); }
    else if (strcmp(line, "SCOHCI") == 0 || strcmp(line, "SCOEV3") == 0) { s_variant = line[3] == 'H' ? 1 : 2; if (s_slc_up) do_capture(); else printf("SLC not up\r\n"); s_variant = 0; }
    else if (strcmp(line, "SCOMSBC") == 0 || strcmp(line, "SCOENH") == 0) { s_variant = line[3] == 'M' ? 3 : 4; if (s_slc_up) do_capture(); else printf("SLC not up\r\n"); s_variant = 0; }
    else if (strcmp(line, "SCOVR") == 0) { s_variant = 5; if (s_slc_up) do_capture(); else printf("SLC not up\r\n"); s_variant = 0; }
    else if (strcmp(line, "SCOS4") == 0 || strcmp(line, "SCOS3") == 0 || strcmp(line, "SCOS1") == 0) { s_variant = 6 + (line[4] == '3') + 2 * (line[4] == '1'); if (s_slc_up) do_capture(); else printf("SLC not up\r\n"); s_variant = 0; }
    else if (strcmp(line, "SCOGO") == 0) { if (s_slc_up) do_capture(); else printf("SLC not up (INQ, then SLC)\r\n"); }
    else if (strcmp(line, "SCOHCIROUTE") == 0) { if (s_working) { CYW43_THREAD_ENTER int r = hci_send_cmd(&s_vsc_sco_pcm, 1, 0, 0, 0, 0); CYW43_THREAD_EXIT printf("SCOHCIROUTE send rc=%d\r\n", r); } else printf("not WORKING\r\n"); }
    else if (strcmp(line, "SCOSTAT") == 0) printf("SCOSTAT pkts=%lu bytes=%lu\r\n", (unsigned long)s_sco_pkts, (unsigned long)s_sco_bytes);
    else if (strcmp(line, "BOOTSEL") == 0) { reset_usb_boot(0, 0); }
    else if (line[0]) printf("debug-remote: unknown command (BTRD/BTDUMP/BTWR)\r\n");
}

int main(void) {
    stdio_init_all();
    sleep_ms(1500);
    printf("btpatch harness: starting\r\n");
    if (cyw43_arch_init()) { printf("cyw43_arch_init FAILED\r\n"); for (;;) tight_loop_contents(); }
    printf("cyw43_arch_init OK\r\n");
    s_hci_cb.callback = &hci_handler;
    hci_add_event_handler(&s_hci_cb);
    l2cap_init();
    sdp_init();
    rfcomm_init();
    hfp_ag_init(1);
    uint32_t feat = (1u << HFP_AGSF_ESCO_S4) | (1u << HFP_AGSF_CODEC_NEGOTIATION) | (1u << HFP_AGSF_VOICE_RECOGNITION_FUNCTION);
    hfp_ag_init_supported_features(feat);
    hfp_ag_init_codecs(sizeof s_codecs, s_codecs);
    hfp_set_sco_packet_types(SCO_PACKET_TYPES_EV3 | SCO_PACKET_TYPES_2EV3); // eSCO only (no HV)
    hci_set_sco_voice_setting(0x60);
    memset(s_sdp_buf, 0, sizeof s_sdp_buf);
    hfp_ag_create_sdp_record_with_codecs(s_sdp_buf, sdp_create_service_record_handle(), 1, "btpatch AG", 0,
                                         (uint16_t)feat, sizeof s_codecs, s_codecs);
    sdp_register_service(s_sdp_buf);
    hfp_ag_register_packet_handler(&hci_handler);
    hci_register_sco_packet_handler(&hci_handler);
    gap_set_local_name("btpatch");
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_ssp_set_authentication_requirement(SSP_IO_AUTHREQ_MITM_PROTECTION_NOT_REQUIRED_GENERAL_BONDING);
    gap_set_class_of_device(0x200408);
    hci_dump_init(hci_dump_embedded_stdout_get_instance());
    hci_dump_enable_packet_log(false);
    hci_dump_enable_log_level(HCI_DUMP_LOG_LEVEL_INFO, 1);
    hci_power_control(HCI_POWER_ON);

    char line[LINE_MAX_LEN];
    size_t n = 0;
    for (;;) {
        int c = getchar_timeout_us(1000);
        if (c == PICO_ERROR_TIMEOUT) continue;
        if (c == '\r' || c == '\n') {
            line[n] = 0;
            n = 0;
            dispatch(line);
        } else if (n < sizeof line - 1) {
            line[n++] = (char)c;
        }
    }
}
