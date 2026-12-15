# cyw43439_bt_sco_bake(<target> [POOL 1conn|default|3conn])
#
# Build-time alternative to calling cyw43439_bt_sco_apply_all_cyw43() at run time: generates a patched copy of the
# pico-sdk's own BT firmware blob (cyw43_btfw_43439.h) in which the SCO patch installs itself inside the BT core during
# boot, and puts it first on <target>'s include path so the SDK's cybt driver downloads it instead of the stock blob.
# The vendor blob is read from YOUR SDK at build time and the result stays in your build tree; nothing vendor-owned
# is stored in or shipped by this repo. Needs: a host C compiler, python3, and the arm-none-eabi binutils (as/ld/objcopy).
# The run-time API keeps working: apply_* sees the hooks already installed and returns OK without touching them,
# and poll() still re-applies after a controller reset.
function(cyw43439_bt_sco_bake target)
    cmake_parse_arguments(BAKE "" "POOL" "" ${ARGN})
    if(NOT BAKE_POOL)
        set(BAKE_POOL default)
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_program(CYW43439_HOST_CC NAMES cc gcc clang REQUIRED)
    if(NOT PICO_CYW43_DRIVER_PATH)
        message(FATAL_ERROR "cyw43439_bt_sco_bake: PICO_CYW43_DRIVER_PATH is not set (call after pico_sdk_init())")
    endif()
    if(PICO_TOOLCHAIN_PATH)
        set(_tc "${PICO_TOOLCHAIN_PATH}/bin")
    else()
        get_filename_component(_tc "${CMAKE_C_COMPILER}" DIRECTORY)
    endif()
    set(_root "${CYW43439_BTPATCH_ROOT}")
    set(_out "${CMAKE_CURRENT_BINARY_DIR}/cyw43439_btfw_baked_${target}")
    set(_src_blob "${PICO_CYW43_DRIVER_PATH}/firmware/cyw43_btfw_43439.h")
    add_custom_command(
        OUTPUT "${_out}/cyw43_btfw_43439.h"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_out}"
        COMMAND ${CYW43439_HOST_CC} -I${_root}/src -o "${_out}/bake_writes"
                ${_root}/tools/bake/bake_writes.c ${_root}/src/cyw43439_bt_sco_fix.c ${_root}/src/cyw43439_bt_sco_hci.c
        COMMAND "${_out}/bake_writes" ${BAKE_POOL} > "${_out}/writes.txt"
        COMMAND ${Python3_EXECUTABLE} ${_root}/tools/bake/bake_btfw.py --in "${_src_blob}" --writes "${_out}/writes.txt"
                --out "${_out}/cyw43_btfw_43439.h" --toolchain "${_tc}"
        DEPENDS ${_root}/tools/bake/bake_writes.c ${_root}/tools/bake/bake_btfw.py ${_root}/tools/bake/boot_installer.py
                ${_root}/src/cyw43439_bt_sco_fix.c ${_root}/src/cyw43439_bt_sco_hci.c ${_root}/src/cyw43439_bt_sco_hci_data.h
                "${_src_blob}"
        COMMENT "cyw43439-btpatch: baking the SCO patch into the BT firmware blob"
        VERBATIM)
    add_custom_target(${target}_btfw_baked DEPENDS "${_out}/cyw43_btfw_43439.h")
    add_dependencies(${target} ${target}_btfw_baked)
    target_include_directories(${target} BEFORE PRIVATE "${_out}")
endfunction()
