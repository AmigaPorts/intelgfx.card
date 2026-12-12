# SPDX-License-Identifier: MPL-2.0
cmake_minimum_required(VERSION 3.14.0)
project(intelgfx.card LANGUAGES C VERSION 1.1)

set(CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(CPM-init)
get_verstring(VERSTRING)

if(NOT TARGET pcie)
    CPMGetPackage(pcie.library)
endif()

if(NOT TARGET rtg3d)
    CPMGetPackage(rtg3d.library)
endif()

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_SOURCE_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

sfdc(sfd/intelgfx.sfd)
target_include_directories(intelgfx INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_library(intelgfx_hardware OBJECT src/hardware.c src/scanout.c)
target_include_directories(intelgfx_hardware PUBLIC include/private)
target_link_libraries(intelgfx_hardware PUBLIC pcie)
target_compile_options(intelgfx_hardware PRIVATE -Os -m68040 -fomit-frame-pointer -ffreestanding -fno-builtin -Wall -Wextra -Werror)

add_executable(intelgfx.card
    src/main.c
    src/edid.c
    src/blitter.c
    src/programmable.c
)

target_include_directories(intelgfx.card PRIVATE include/private)
target_compile_definitions(intelgfx.card PRIVATE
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
target_link_libraries(intelgfx.card PRIVATE intelgfx_hardware intelgfx_render intelgfx pcie rtg3d gcc)

check_rom(intelgfx.card intelgfx.card)
bin_to_header(intelgfx.card)

install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/intelgfx.card DESTINATION Libs/Picasso96)

add_library(intelgfx_program STATIC src/program.c)
target_include_directories(intelgfx_program PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")
target_compile_options(intelgfx_program PRIVATE -Os -m68020 -ffreestanding -fno-builtin -Wall -Wextra -Werror)
install(TARGETS intelgfx_program ARCHIVE DESTINATION lib)
install(FILES include/intelgfx/program.h include/intelgfx/render.h DESTINATION include/intelgfx)
install(FILES sfd/intelgfx.sfd DESTINATION Developer/sfd)
install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/include/ DESTINATION include)

add_executable(IntelGfxInfo src/info.c)
target_link_libraries(IntelGfxInfo PRIVATE intelgfx_hardware)
target_compile_options(IntelGfxInfo PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelGfxInfo PRIVATE -m68040)
install(TARGETS IntelGfxInfo RUNTIME DESTINATION Utilities)
install(FILES LICENSE README.md DESTINATION Documentation/intelgfx.card)

add_executable(IntelEdidTest EXCLUDE_FROM_ALL tests/edid.c src/edid.c)
target_include_directories(IntelEdidTest PRIVATE include/private)
target_link_libraries(IntelEdidTest PRIVATE pcie)
target_compile_options(IntelEdidTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelEdidTest PRIVATE -m68040)

add_executable(IntelRenderSurfaceTest EXCLUDE_FROM_ALL tests/render_surface.c src/render_surface.c)
target_include_directories(IntelRenderSurfaceTest PRIVATE include/private)
target_compile_options(IntelRenderSurfaceTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelRenderSurfaceTest PRIVATE -m68040)

add_library(intelgfx_render STATIC EXCLUDE_FROM_ALL
    src/blitter_copy.c
    src/render_allocation.c
    src/render_batch.c
    src/render_constants.c
    src/render_context.c
    src/render_copy.c
    src/render_draw.c
    src/render_drawable.c
    src/render_engine.c
    src/render_fill.c
    src/render_owner.c
    src/render_pipeline.c
    src/render_power.c
    src/render_probe.c
    src/render_queue.c
    src/render_region.c
    src/render_resources.c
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
target_compile_options(intelgfx_render PRIVATE -Os -m68040 -ffreestanding -fno-builtin -Wall -Wextra -Werror)

add_executable(IntelRcsTest EXCLUDE_FROM_ALL tests/render_batch.c tests/render_pipeline.c tests/render_draw.c tests/render_engine.c tests/render_queue.c tests/render_region.c tests/render_wake.c)
target_compile_definitions(IntelRcsTest PRIVATE INTEL_TEST_PCI_REGION)
target_link_libraries(IntelRcsTest PRIVATE intelgfx_render pcie)
target_compile_options(IntelRcsTest PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelRcsTest PRIVATE -m68040)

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

add_executable(Intel3DSmoke EXCLUDE_FROM_ALL tests/programmable.c)
target_link_libraries(Intel3DSmoke PRIVATE intelgfx intelgfx_program)
target_compile_options(Intel3DSmoke PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelP96CopyTest PRIVATE -m68040)
