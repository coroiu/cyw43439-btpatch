// Some locally-modified pico-sdk trees carry tinyusb instrumentation hooks. These no-op definitions
// let the harness link against both stock and such modified SDKs. Unused (harmless) on a stock SDK.
#include <stdint.h>
volatile unsigned int pl_ep_double_arm_count[32];
volatile unsigned int pl_ep_inactive_xfer_count[32];
void pl_usb_sof_isr_sample(uint32_t frame_count) { (void)frame_count; }
