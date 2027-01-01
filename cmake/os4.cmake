# SPDX-License-Identifier: MPL-2.0
add_library(intelgfx_display STATIC src/os4/board.c src/backlight.c src/blitter.c src/programmable.c)
target_link_libraries(intelgfx_display PUBLIC intelgfx_hardware intelgfx_render)

add_executable(intelgfx.card src/os4/resident.c)
target_link_libraries(intelgfx.card PRIVATE intelgfx_display gcc)
target_compile_definitions(intelgfx.card PRIVATE
    VERSION_STRING="${VERSTRING}"
    LIBRARY_VERSION=${PROJECT_VERSION_MAJOR}
    LIBRARY_REVISION=${PROJECT_VERSION_MINOR}
    LIBRARY_NAME="${PROJECT_NAME}"
)

foreach(target intelgfx_hardware intelgfx_render intelgfx_program intelgfx_display intelgfx.card)
    target_compile_definitions(${target} PRIVATE __USE_OLD_TIMEVAL__ UINTPTR_MAX=__UINTPTR_MAX__)
    target_compile_options(${target} PRIVATE -O2 -ffreestanding -fno-builtin -fno-common -fno-pic -msdata=none
        -fno-unwind-tables -fno-asynchronous-unwind-tables -Wall -Wextra -Werror)
endforeach()
target_compile_definitions(intelgfx_hardware PRIVATE __USE_INLINE__ __NOGLOBALIFACE__)

set(script "${CMAKE_CURRENT_SOURCE_DIR}/src/os4/module.lds")
target_link_options(intelgfx.card PRIVATE -nostdlib -nostartfiles -Wl,--emit-relocs,-e,0
    "-Wl,-T${script}" "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/intelgfx.card.map")
set_property(TARGET intelgfx.card APPEND PROPERTY LINK_DEPENDS "${script}")
install(TARGETS intelgfx.card DESTINATION Kickstart)
install(FILES include/interfaces/intelgfx.h DESTINATION include/interfaces)

add_executable(IntelHardwareTest EXCLUDE_FROM_ALL tests/hardware_os4.c)
target_link_libraries(IntelHardwareTest PRIVATE intelgfx_display)
target_compile_definitions(IntelHardwareTest PRIVATE __USE_OLD_TIMEVAL__ UINTPTR_MAX=__UINTPTR_MAX__)
target_compile_options(IntelHardwareTest PRIVATE -Os -Wall -Wextra -Werror -fno-builtin)

add_executable(Intel3DSmoke EXCLUDE_FROM_ALL tests/programmable.c)
target_link_libraries(Intel3DSmoke PRIVATE intelgfx_program)
target_compile_definitions(Intel3DSmoke PRIVATE __USE_INLINE__ __USE_OLD_TIMEVAL__)
target_compile_options(Intel3DSmoke PRIVATE -Os -Wall -Wextra -Werror)
