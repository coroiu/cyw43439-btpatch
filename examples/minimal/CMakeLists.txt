# Minimal consumer of cyw43439-btpatch (Pimoroni Pico Plus 2 W). Build:
#   export PICO_SDK_PATH=<pico-sdk 2.1.1>
#   cmake -B build -DCMAKE_ASM_COMPILER=<arm-none-eabi-gcc>   &&   cmake --build build
# Tested with pico-sdk 2.1.1 via both add_subdirectory() and FetchContent.
cmake_minimum_required(VERSION 3.13)
set(PICO_BOARD pimoroni_pico_plus2_w_rp2350)
include(pico_sdk_import.cmake)
project(btpatch_minimal C CXX ASM)
pico_sdk_init()
add_compile_definitions(CYW43_LWIP=0)          # BT-only app, no lwIP

include(FetchContent)
FetchContent_Declare(cyw43439_btpatch
    GIT_REPOSITORY https://github.com/coroiu/cyw43439-btpatch.git
    GIT_TAG v0.3.4)
FetchContent_MakeAvailable(cyw43439_btpatch)
# (or: add_subdirectory(path/to/cyw43439-btpatch) )

add_executable(app main.c)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR})   # btstack_config.h
target_link_libraries(app PRIVATE pico_stdlib pico_cyw43_arch_threadsafe_background
                      pico_btstack_cyw43 pico_btstack_classic cyw43439_bt_sco)
pico_enable_stdio_usb(app 1)
target_compile_definitions(app PRIVATE PICO_STDIO_USB_CONNECTION_WITHOUT_DTR=1)   # console readable without a terminal
pico_add_extra_outputs(app)
