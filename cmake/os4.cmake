# SPDX-License-Identifier: MPL-2.0
add_library(intelgfx_display STATIC src/os4/board.c ${display_sources})
target_link_libraries(intelgfx_display PUBLIC intelgfx_hardware intelgfx_render)
target_compile_options(intelgfx_display PRIVATE ${driver_flags})

target_sources(intelgfx.card PRIVATE src/os4/resident.c)
target_link_libraries(intelgfx.card PRIVATE intelgfx_display gcc)
target_link_options(intelgfx.card PRIVATE -Wl,--emit-relocs,-e,0)

foreach(target intelgfx_hardware intelgfx_render intelgfx_program intelgfx_display intelgfx.card)
    target_compile_definitions(${target} PRIVATE __USE_OLD_TIMEVAL__ UINTPTR_MAX=__UINTPTR_MAX__)
    target_compile_options(${target} PRIVATE -O2 -fno-common -fno-pic -msdata=none
        -fno-unwind-tables -fno-asynchronous-unwind-tables)
endforeach()
target_compile_definitions(intelgfx_hardware PRIVATE __USE_INLINE__ __NOGLOBALIFACE__)

install(TARGETS intelgfx.card DESTINATION Kickstart)
install(FILES sfd/os4/intelgfx.sfd DESTINATION Developer/sfd)

intel_test(IntelHardwareTest tests/hardware_os4.c)
target_link_libraries(IntelHardwareTest PRIVATE intelgfx_display)
target_compile_options(IntelHardwareTest PRIVATE -fno-builtin)
