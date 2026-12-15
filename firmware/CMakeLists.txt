cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pimoroni_pico_plus2_w_rp2350 CACHE STRING "Board type")
include(pico_sdk_import.cmake)
project(btpatch_harness C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

# Global defines: BT only (no lwip), 48KB stack (cyw43 BT fw load overflowed 8-16KB).
add_compile_definitions(
    CYW43_LWIP=0
    PICO_STACK_SIZE=0xC000
    PICO_STDIO_USB_CONNECTION_WITHOUT_DTR=1
)

# the INTERFACE target cyw43439_bt_sco compiles the cyw43 binding in this target; no separate STATIC library needed
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../src cyw43439_bt_sco_fix_build)
add_executable(btpatch_harness main.c sdk_patch_stubs.c)
target_include_directories(btpatch_harness PRIVATE ${CMAKE_CURRENT_LIST_DIR}) # btstack_config.h
# -DBAKED_BLOB_DIR=<dir with a patched cyw43_btfw_43439.h>: use the baked firmware blob instead of the SDK's
if(BAKED_BLOB_DIR)
    target_include_directories(btpatch_harness BEFORE PRIVATE ${BAKED_BLOB_DIR})
endif()
if(BTPATCH_BAKE)
    cyw43439_bt_sco_bake(btpatch_harness)   # build-time patch: the controller boots already patched
endif()
if(DEFINED BTPATCH_AUTOFIX)
    target_compile_definitions(btpatch_harness PRIVATE BTPATCH_AUTOFIX=${BTPATCH_AUTOFIX})
endif()
target_link_libraries(btpatch_harness PRIVATE
    pico_stdlib
    hardware_watchdog
    pico_cyw43_arch_threadsafe_background
    pico_btstack_cyw43
    pico_btstack_classic
    pico_btstack_sbc_encoder
    pico_btstack_sbc_decoder
    cyw43439_bt_sco
)
target_link_options(btpatch_harness PRIVATE -Wl,--wrap=hci_send_cmd)
# USB CDC console, readable without a host terminal asserting DTR.
pico_enable_stdio_usb(btpatch_harness 1)
pico_enable_stdio_uart(btpatch_harness 0)
pico_add_extra_outputs(btpatch_harness)
