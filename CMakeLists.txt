# SPDX-License-Identifier: MPL-2.0
cmake_minimum_required(VERSION 3.14.0)
project(intelgfx.card LANGUAGES C VERSION 1.0)

set(CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(CPM-init)

if(NOT TARGET pcie)
    CPMGetPackage(pcie.library)
endif()

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_SOURCE_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

add_library(hardware_intelgfxinfo OBJECT src/hardware.c)
target_include_directories(hardware_intelgfxinfo PUBLIC include/private)
target_link_libraries(hardware_intelgfxinfo PUBLIC pcie)
target_compile_options(hardware_intelgfxinfo PRIVATE -Os -m68040 -fomit-frame-pointer -ffreestanding -fno-builtin -Wall -Wextra -Werror)

add_executable(IntelGfxInfo src/info.c)
target_link_libraries(IntelGfxInfo PRIVATE hardware_intelgfxinfo)
target_compile_options(IntelGfxInfo PRIVATE -Os -m68040 -Wall -Wextra -Werror)
target_link_options(IntelGfxInfo PRIVATE -m68040)
install(TARGETS IntelGfxInfo RUNTIME DESTINATION Utilities)
install(FILES LICENSE README.md DESTINATION Documentation/intelgfx.card)
