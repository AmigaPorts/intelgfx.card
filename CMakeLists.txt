# SPDX-License-Identifier: MPL-2.0
cmake_minimum_required(VERSION 3.14.0)
project(intelgfx.card LANGUAGES C VERSION 1.2)

option(INTEL_GPU_DIAGNOSTICS "Collect draw statistics and capture failed GPU submissions in T:" OFF)

set(CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(CPM-init)
get_verstring(VERSTRING)

if(NOT TARGET pcie)
    CPMGetPackage(pcie.library)
endif()

if(NOT AMIGAOS4 AND NOT TARGET rtg3d)
    CPMGetPackage(rtg3d.library)
endif()

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_SOURCE_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

add_library(intelgfx_hardware OBJECT src/hardware.c src/scanout.c)
target_include_directories(intelgfx_hardware PUBLIC include/private)
target_link_libraries(intelgfx_hardware PUBLIC pcie)

if(NOT AMIGAOS4)
sfdc(sfd/intelgfx.sfd)
target_include_directories(intelgfx INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_compile_options(intelgfx_hardware PRIVATE -Os -m68040 -fomit-frame-pointer -ffreestanding -fno-builtin -Wall -Wextra -Werror)

add_executable(intelgfx.card
    src/main.c
    src/backlight.c
    src/edid.c
    src/blitter.c
    src/programmable.c
    src/rtg3d_trial.c src/rtg_program.c src/intel_draw.c src/rtg_compiler.c
)

target_include_directories(intelgfx.card PRIVATE include/private)
target_compile_definitions(intelgfx.card PRIVATE
    $<$<BOOL:${INTEL_GPU_DIAGNOSTICS}>:INTEL_GPU_DIAGNOSTICS>
    VERSION_STRING="${VERSTRING}"
    LIBRARY_VERSION=${PROJECT_VERSION_MAJOR}
    LIBRARY_REVISION=${PROJECT_VERSION_MINOR}
    LIBRARY_NAME="${PROJECT_NAME}"
)
target_compile_options(intelgfx.card PRIVATE -Os -m68040 -fomit-frame-pointer
    -ffreestanding -fno-builtin -fno-common -Wall -Wextra -Werror)
set_property(TARGET intelgfx.card APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ldscript.lds")
target_link_options(intelgfx.card PRIVATE -m68020 -nostdlib -nostartfiles -s
    "-Wl,-T${CMAKE_CURRENT_SOURCE_DIR}/ldscript.lds"
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/intelgfx.card.map")
target_link_libraries(intelgfx.card PRIVATE intelgfx_hardware intelgfx_render intelgfx rtg3d pcie gcc)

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

endif()

add_library(intelgfx_program STATIC src/program.c)
target_include_directories(intelgfx_program PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")

install(TARGETS intelgfx_program ARCHIVE DESTINATION lib)
install(FILES include/intelgfx/program.h include/intelgfx/render.h DESTINATION include/intelgfx)

if(NOT AMIGAOS4)
target_compile_options(intelgfx_program PRIVATE -Os -m68020 -ffreestanding -fno-builtin -Wall -Wextra -Werror)
install(FILES sfd/intelgfx.sfd DESTINATION Developer/sfd)
install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/include/ DESTINATION include)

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
install(FILES LICENSE README.md DESTINATION Documentation/intelgfx.card)

add_executable(IntelBacklightTest EXCLUDE_FROM_ALL tests/backlight.c src/backlight.c)
target_include_directories(IntelBacklightTest PRIVATE include/private)
target_link_libraries(IntelBacklightTest PRIVATE pcie)
target_compile_options(IntelBacklightTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelBacklightTest PRIVATE -m68040)

add_executable(IntelEdidTest EXCLUDE_FROM_ALL tests/edid.c src/edid.c)
target_include_directories(IntelEdidTest PRIVATE include/private)
target_link_libraries(IntelEdidTest PRIVATE pcie)
target_compile_options(IntelEdidTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelEdidTest PRIVATE -m68040)

add_executable(IntelRenderSurfaceTest EXCLUDE_FROM_ALL tests/render_surface.c src/render_surface.c)
target_include_directories(IntelRenderSurfaceTest PRIVATE include/private)
target_compile_options(IntelRenderSurfaceTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelRenderSurfaceTest PRIVATE -m68040)

endif()

add_library(intelgfx_render STATIC EXCLUDE_FROM_ALL
    src/blitter_copy.c
    src/render_allocation.c
    src/render_batch.c
    src/render_constants.c
    src/render_context.c
    src/render_copy.c
    src/render_depth.c
    src/blend_state.c
    src/depth_state.c
    src/depth_attachment.c
    src/render_draw.c
    src/render_drawable.c
    src/render_engine.c
    src/render_fill.c
    src/fence_wait.c src/render_owner.c
    src/render_pipeline.c
    src/render_power.c
    src/render_probe.c
    src/render_queue.c
    src/render_region.c
    src/render_resources.c
    src/mip_layout.c
    src/render_sampler.c
    src/render_service.c
    src/render_stream.c
    src/render_surface.c
    src/render_tables.c
    src/render_target.c
    src/render_wake.c
    src/render_workspace.c
    src/sampled_image.c
    src/texture_binding.c
)
target_include_directories(intelgfx_render PUBLIC include/private)
target_link_libraries(intelgfx_render PUBLIC intelgfx_program PRIVATE pcie)

if(AMIGAOS4)
    include(cmake/os4.cmake)
else()
target_compile_options(intelgfx_render PRIVATE -Os -m68040 -ffreestanding -fno-builtin -Wall -Wextra -Werror)

add_executable(IntelRcsTest EXCLUDE_FROM_ALL tests/render_batch.c tests/render_pipeline.c tests/render_draw.c tests/render_engine.c tests/render_queue.c tests/render_region.c tests/render_wake.c)
target_compile_definitions(IntelRcsTest PRIVATE INTEL_TEST_PCI_REGION)
target_link_libraries(IntelRcsTest PRIVATE intelgfx_render pcie)
target_compile_options(IntelRcsTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelRcsTest PRIVATE -m68040)

add_executable(IntelRenderServiceTest EXCLUDE_FROM_ALL tests/render_service.c)
target_link_libraries(IntelRenderServiceTest PRIVATE intelgfx_render)
target_compile_options(IntelRenderServiceTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelRenderServiceTest PRIVATE -m68040)

add_executable(IntelBcsEngineTest EXCLUDE_FROM_ALL tests/blitter_engine.c tests/blitter_fixture.c)
target_link_libraries(IntelBcsEngineTest PRIVATE intelgfx_render)
target_compile_options(IntelBcsEngineTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelBcsEngineTest PRIVATE -m68040)

add_executable(IntelBcsCopyTest EXCLUDE_FROM_ALL tests/blitter_copy.c src/blitter_copy.c src/render_tables.c)
target_include_directories(IntelBcsCopyTest PRIVATE include/private)
target_compile_options(IntelBcsCopyTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelBcsCopyTest PRIVATE -m68040)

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

add_executable(Intel3DSmoke EXCLUDE_FROM_ALL tests/programmable.c)
target_link_libraries(Intel3DSmoke PRIVATE intelgfx intelgfx_program)
target_compile_options(Intel3DSmoke PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(Intel3DSmoke PRIVATE -m68040)

target_compile_definitions(intelgfx.card PRIVATE INTEL_RTG3D_TRIAL INTEL_RTG3D_AUTO_TRIAL)
add_executable(IntelRTGTrial tests/rtg3d_trial.c)
target_compile_options(IntelRTGTrial PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_libraries(IntelRTGTrial PRIVATE intelgfx rtg3d)
set_source_files_properties(src/rtg3d_trial.c src/intel_draw.c src/render_batch.c PROPERTIES COMPILE_OPTIONS -m68881)


add_executable(IntelApertureInfo tests/extent.c)
target_link_libraries(IntelApertureInfo PRIVATE intelgfx_hardware)
target_compile_options(IntelApertureInfo PRIVATE -Os -m68040 -fomit-frame-pointer)
target_link_options(IntelApertureInfo PRIVATE -m68040)

target_link_libraries(intelgfx_hardware PUBLIC intelgfx_render)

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
endif()
