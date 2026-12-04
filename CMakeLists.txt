# SPDX-License-Identifier: MPL-2.0
cmake_minimum_required(VERSION 3.14.0)
project(intelgfx.card LANGUAGES C VERSION 1.0)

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

add_library(intelgfx_hardware OBJECT src/hardware.c src/scanout.c)
target_include_directories(intelgfx_hardware PUBLIC include/private)
target_link_libraries(intelgfx_hardware PUBLIC pcie)
target_compile_options(intelgfx_hardware PRIVATE -Os -m68040 -fomit-frame-pointer -ffreestanding -fno-builtin -Wall -Wextra -Werror)

add_executable(intelgfx.card
    src/main.c
    src/edid.c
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
target_link_libraries(intelgfx.card PRIVATE intelgfx_hardware pcie rtg3d gcc)

check_rom(intelgfx.card intelgfx.card)
bin_to_header(intelgfx.card)

install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/intelgfx.card DESTINATION Libs/Picasso96)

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
