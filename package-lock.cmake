# CPM Package Lock
# This file should be committed to version control

# CPMLicenses.cmake
CPMDeclarePackage(CPMLicenses.cmake
  VERSION 0.0.4
  GITHUB_REPOSITORY TheLartians/CPMLicenses.cmake
)
# Common CMake additions for Amiga
CPMDeclarePackage(CMakeAmigaCommon
  VERSION 1.0.9
  GIT_TAG 643f6aed4d688a57c5aade09a4da745f76034b3a
  GITHUB_REPOSITORY AmigaPorts/cmake-amiga-common-library
)
# Emu68 devicetree.resource
CPMDeclarePackage(devicetree.resource
  GIT_TAG 064095a749f72df8fa5165670a7ed16911a566c7
  GITHUB_REPOSITORY michalsc/devicetree.resource
  EXCLUDE_FROM_ALL YES
)
# Emu68 pcie.library
CPMDeclarePackage(pcie.library
  GIT_TAG 4d04f1986b41fcc425b1566ea447dd90a817c58c
  GITHUB_REPOSITORY AmigaPorts/pcie.library
  EXCLUDE_FROM_ALL YES
)

# Shared Picasso96 provider ABI
CPMDeclarePackage(rtg3d.library
  GIT_TAG d9e88761dec78a557327f75c4eba5feac60de1a0
  GITHUB_REPOSITORY AmigaPorts/rtg3d.library
  EXCLUDE_FROM_ALL YES
)
