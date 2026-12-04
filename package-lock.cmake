# CPM Package Lock
# This file should be committed to version control

# CPMLicenses.cmake
CPMDeclarePackage(CPMLicenses.cmake
  VERSION 0.0.4
  GITHUB_REPOSITORY TheLartians/CPMLicenses.cmake
)
# Common CMake additions for Amiga
CPMDeclarePackage(CMakeAmigaCommon
  GIT_TAG 1.0.9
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
  GIT_TAG e325a48f98fe7bcb9018254059ee275082890f8b
  GITHUB_REPOSITORY AmigaPorts/pcie.library
  EXCLUDE_FROM_ALL YES
)

# Shared Picasso96 provider ABI
CPMDeclarePackage(rtg3d.library
  GIT_TAG d8006816d7fa4473330575786729dd342226fd6a
  GITHUB_REPOSITORY AmigaPorts/rtg3d.library
  EXCLUDE_FROM_ALL YES
)
