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

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_SOURCE_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

set(panel_sources src/backlight.c)
if(AMIGAOS4)
    sfdc(sfd/os4/intelgfx.sfd)
    set(linker_script src/os4/module.lds)
else()
    sfdc(sfd/intelgfx.sfd)
    if(NOT TARGET rtg3d)
        CPMGetPackage(rtg3d.library)
    endif()
    list(APPEND panel_sources src/edid.c)
    set(linker_script ldscript.lds)
endif()
target_include_directories(intelgfx INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(display_sources ${panel_sources} src/blitter.c src/programmable.c)

add_library(intelgfx_program STATIC src/program.c)
target_include_directories(intelgfx_program PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")

install(TARGETS intelgfx_program ARCHIVE DESTINATION lib)
install(FILES include/intelgfx/program.h include/intelgfx/render.h DESTINATION include/intelgfx)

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

add_library(intelgfx_hardware OBJECT src/hardware.c src/scanout.c)
target_include_directories(intelgfx_hardware PUBLIC include/private)
target_link_libraries(intelgfx_hardware PUBLIC pcie)

add_executable(intelgfx.card)
target_link_libraries(intelgfx.card PRIVATE intelgfx)
target_compile_definitions(intelgfx.card PRIVATE
    VERSION_STRING="${VERSTRING}"
    LIBRARY_VERSION=${PROJECT_VERSION_MAJOR}
    LIBRARY_REVISION=${PROJECT_VERSION_MINOR}
    LIBRARY_NAME="${PROJECT_NAME}"
)
set(script "${CMAKE_CURRENT_SOURCE_DIR}/${linker_script}")
set_property(TARGET intelgfx.card APPEND PROPERTY LINK_DEPENDS "${script}")
target_link_options(intelgfx.card PRIVATE -nostdlib -nostartfiles
    "-Wl,-T${script}" "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/intelgfx.card.map")

set(driver_flags -ffreestanding -fno-builtin -Wall -Wextra -Werror)
foreach(target intelgfx_hardware intelgfx_render intelgfx_program intelgfx.card)
    target_compile_options(${target} PRIVATE ${driver_flags})
endforeach()

install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/include/" DESTINATION include)
install(FILES LICENSE README.md DESTINATION Documentation/intelgfx.card)

function(intel_test target)
    add_executable(${target} EXCLUDE_FROM_ALL ${ARGN})
    target_include_directories(${target} PRIVATE include/private)
    target_compile_options(${target} PRIVATE -Os -Wall -Wextra -Werror)
    if(AMIGAOS4)
        target_compile_definitions(${target} PRIVATE __USE_INLINE__ __USE_OLD_TIMEVAL__ UINTPTR_MAX=__UINTPTR_MAX__)
    else()
        target_compile_options(${target} PRIVATE -m68040)
        target_link_options(${target} PRIVATE -m68040)
    endif()
endfunction()

intel_test(Intel3DSmoke tests/programmable.c)
target_link_libraries(Intel3DSmoke PRIVATE intelgfx intelgfx_program)

intel_test(IntelBacklightTest tests/backlight.c src/backlight.c)
target_link_libraries(IntelBacklightTest PRIVATE pcie)
intel_test(IntelRenderSurfaceTest tests/render_surface.c src/render_surface.c)
intel_test(IntelBcsCopyTest tests/blitter_copy.c src/blitter_copy.c src/render_tables.c)
intel_test(IntelBcsEngineTest tests/blitter_engine.c tests/blitter_fixture.c)
target_link_libraries(IntelBcsEngineTest PRIVATE intelgfx_render)
intel_test(IntelRenderServiceTest tests/render_service.c)
target_link_libraries(IntelRenderServiceTest PRIVATE intelgfx_render)
intel_test(IntelRcsTest tests/render_batch.c tests/render_pipeline.c tests/render_draw.c
    tests/render_engine.c tests/render_queue.c tests/render_region.c tests/render_wake.c)
target_compile_definitions(IntelRcsTest PRIVATE INTEL_TEST_PCI_REGION)
target_link_libraries(IntelRcsTest PRIVATE intelgfx_render pcie)

if(AMIGAOS4)
    include(cmake/os4.cmake)
else()
    include(cmake/m68k.cmake)
endif()
