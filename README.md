# intelgfx.card

AmigaOS Picasso96 driver in development for Intel UHD Graphics 620 (8086:5917).
The standalone build currently provides IntelGfxInfo, which reads the primary
display planes through pcie.library. Register definitions follow Intel’s
[Kaby Lake graphics manuals](https://www.intel.com/content/www/us/en/docs/graphics-for-linux/developer-reference/1-0/kaby-lake.html).

Build with the m68k-amigaos toolchain using `cmake -S . -B build` and
`cmake --build build`. Licensed under MPL-2.0.
