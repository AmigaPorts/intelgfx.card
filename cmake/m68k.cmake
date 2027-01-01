# SPDX-License-Identifier: MPL-2.0
target_compile_options(intelgfx_program PRIVATE -Os -m68020)
target_compile_options(intelgfx_render PRIVATE -Os -m68040)
target_compile_options(intelgfx_hardware PRIVATE -Os -m68040 -fomit-frame-pointer)
target_link_libraries(intelgfx_hardware PUBLIC intelgfx_render)

target_sources(intelgfx.card PRIVATE src/main.c ${display_sources}
    src/rtg3d_trial.c src/rtg_program.c src/intel_draw.c src/rtg_compiler.c)
target_compile_definitions(intelgfx.card PRIVATE INTEL_RTG3D_TRIAL INTEL_RTG3D_AUTO_TRIAL
    $<$<BOOL:${INTEL_GPU_DIAGNOSTICS}>:INTEL_GPU_DIAGNOSTICS>)
target_compile_options(intelgfx.card PRIVATE -Os -m68040 -fomit-frame-pointer -fno-common)
target_link_options(intelgfx.card PRIVATE -m68020 -s)
target_link_libraries(intelgfx.card PRIVATE intelgfx_hardware intelgfx_render rtg3d pcie gcc)
set_source_files_properties(src/rtg3d_trial.c src/intel_draw.c src/render_batch.c PROPERTIES COMPILE_OPTIONS -m68881)

check_rom(intelgfx.card intelgfx.card)
bin_to_header(intelgfx.card)

install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/intelgfx.card DESTINATION Libs/Picasso96)
install(FILES tools/intelglslc/kbl.json DESTINATION Libs/intelgfx)

set(INTELGLSLC_PACKAGE_DIR "" CACHE PATH "Directory containing the AmigaOS Intel compiler and its licence notices")
if(INTELGLSLC_PACKAGE_DIR)
    if(NOT EXISTS "${INTELGLSLC_PACKAGE_DIR}/Libs/intelgfx/intelglslc"
        OR NOT IS_DIRECTORY "${INTELGLSLC_PACKAGE_DIR}/licences")
        message(FATAL_ERROR "The Intel compiler package must contain Libs/intelgfx/intelglslc and licences/")
    endif()
    install(PROGRAMS "${INTELGLSLC_PACKAGE_DIR}/Libs/intelgfx/intelglslc" DESTINATION Libs/intelgfx)
    install(DIRECTORY "${INTELGLSLC_PACKAGE_DIR}/licences/" DESTINATION Documentation/intelgfx.card/intelglslc)
endif()
install(FILES sfd/intelgfx.sfd DESTINATION Developer/sfd)

add_executable(IntelGfxInfo src/info.c)
target_link_libraries(IntelGfxInfo PRIVATE intelgfx_hardware)
target_compile_options(IntelGfxInfo PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelGfxInfo PRIVATE -m68040)
install(TARGETS IntelGfxInfo RUNTIME DESTINATION Utilities)
add_executable(IntelBrightness src/brightness.c)
target_link_libraries(IntelBrightness PRIVATE intelgfx)
target_compile_options(IntelBrightness PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelBrightness PRIVATE -m68040)
install(TARGETS IntelBrightness RUNTIME DESTINATION Utilities)

intel_test(IntelEdidTest tests/edid.c src/edid.c)
target_link_libraries(IntelEdidTest PRIVATE pcie)

# Opt-in hardware qualification. The test monitor has its own Resident name
# and is never installed. Only its explicit CLI request can submit GPU work.
add_executable(IntelRcsProbe.card EXCLUDE_FROM_ALL src/main.c src/edid.c tests/render_fixture.c tests/blitter_fixture.c)
target_include_directories(IntelRcsProbe.card PRIVATE include/private tests)
target_compile_definitions(IntelRcsProbe.card PRIVATE INTEL_FIXTURE
    VERSION_STRING="$VER: IntelRcsProbe.card 1.0" LIBRARY_VERSION=1 LIBRARY_REVISION=0
    LIBRARY_NAME="IntelRcsProbe.card")
target_compile_options(IntelRcsProbe.card PRIVATE -Os -m68040 -fomit-frame-pointer
    -ffreestanding -fno-builtin -fno-common -Wall -Wextra -Werror)
set_property(TARGET IntelRcsProbe.card APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ldscript.lds")
target_link_options(IntelRcsProbe.card PRIVATE -m68020 -nostdlib -nostartfiles -s
    "-Wl,-T${CMAKE_CURRENT_SOURCE_DIR}/ldscript.lds"
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/IntelRcsProbe.card.map")
target_link_libraries(IntelRcsProbe.card PRIVATE intelgfx_render intelgfx_hardware pcie gcc)

add_executable(IntelRcsDraw EXCLUDE_FROM_ALL tests/render_client.c)
target_link_libraries(IntelRcsDraw PRIVATE intelgfx_program)
target_compile_options(IntelRcsDraw PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelRcsDraw PRIVATE -m68040)

add_executable(IntelP96CopyTest EXCLUDE_FROM_ALL tests/p96_copy.c)
target_link_libraries(IntelP96CopyTest PRIVATE intelgfx_hardware)
target_compile_options(IntelP96CopyTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelP96CopyTest PRIVATE -m68040)

add_executable(IntelRTGTrial tests/rtg3d_trial.c)
target_compile_options(IntelRTGTrial PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_libraries(IntelRTGTrial PRIVATE intelgfx rtg3d)
add_executable(IntelApertureInfo tests/extent.c)
target_link_libraries(IntelApertureInfo PRIVATE intelgfx_hardware)
target_compile_options(IntelApertureInfo PRIVATE -Os -m68040 -fomit-frame-pointer)
target_link_options(IntelApertureInfo PRIVATE -m68040)

add_executable(IntelScanCapture tests/capture.c)
target_link_libraries(IntelScanCapture PRIVATE intelgfx_hardware)
target_compile_options(IntelScanCapture PRIVATE -Os -m68040 -fomit-frame-pointer)
target_link_options(IntelScanCapture PRIVATE -m68040)

# Exercise the same provider sources used by the built card.
get_target_property(stage_sources intelgfx.card SOURCES)
list(REMOVE_ITEM stage_sources src/rtg3d_trial.c src/programmable.c)
add_executable(IntelReadbackCheck EXCLUDE_FROM_ALL tests/readback_check.c tests/native_fixture.c ${stage_sources})
target_include_directories(IntelReadbackCheck BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" include/private)
target_compile_definitions(IntelReadbackCheck PRIVATE INTEL_RTG3D_TRIAL INTEL_RTG3D_AUTO_TRIAL
    VERSION_STRING="${VERSTRING}" LIBRARY_VERSION=1 LIBRARY_REVISION=1 LIBRARY_NAME="intelgfx.card")
target_compile_options(IntelReadbackCheck PRIVATE -Os -m68040 -m68881 -fomit-frame-pointer -Wall -Wextra -Werror)
target_link_libraries(IntelReadbackCheck PRIVATE intelgfx_hardware intelgfx_render intelgfx rtg3d pcie gcc)

add_executable(IntelNamedColorCheck EXCLUDE_FROM_ALL tests/named_color_check.c)
target_include_directories(IntelNamedColorCheck PRIVATE include/private tests)
target_link_libraries(IntelNamedColorCheck PRIVATE intelgfx_render gcc)
target_compile_options(IntelNamedColorCheck PRIVATE -Os -m68040 -m68881 -fomit-frame-pointer -Wall -Wextra -Werror)
add_executable(IntelNamedAdapter EXCLUDE_FROM_ALL tests/adapter_check.c tests/adapter_native.c ${stage_sources})
target_include_directories(IntelNamedAdapter BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" include/private)
target_compile_definitions(IntelNamedAdapter PRIVATE INTEL_RTG3D_TRIAL INTEL_RTG3D_AUTO_TRIAL
    VERSION_STRING="${VERSTRING}" LIBRARY_VERSION=1 LIBRARY_REVISION=1 LIBRARY_NAME="intelgfx.card")
target_compile_options(IntelNamedAdapter PRIVATE -Os -m68040 -m68881 -fomit-frame-pointer -Wall -Wextra -Werror)
target_link_libraries(IntelNamedAdapter PRIVATE intelgfx_hardware intelgfx_render intelgfx rtg3d pcie gcc)

add_executable(IntelEdpStatus EXCLUDE_FROM_ALL tests/edp_status.c)
target_link_libraries(IntelEdpStatus PRIVATE intelgfx_hardware)
target_compile_options(IntelEdpStatus PRIVATE -Os -m68040 -fomit-frame-pointer -Wall -Wextra -Werror)

add_executable(IntelShaderDivisionTest EXCLUDE_FROM_ALL tests/shader_division.c)
target_link_libraries(IntelShaderDivisionTest PRIVATE rtg3d)
target_compile_options(IntelShaderDivisionTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelShaderDivisionTest PRIVATE -m68040)
