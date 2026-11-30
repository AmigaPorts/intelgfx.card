# intelgfx.card

AmigaOS Picasso96 driver for the Intel UHD Graphics 620 (`8086:5917`).
The internal eDP panel runs at its firmware-selected native timing in RGB565 or
32-bit direct colour. Picasso96 handles drawing in software.

Install `intelgfx.card` in `LIBS:Picasso96/`, set `BOARDTYPE=intelgfx` on a
Picasso96 monitor in `DEVS:Monitors/`, and select the UHD620 mode in ScreenMode
preferences. Requires `pcie.library` 2.0 or later.

Build with the m68k-amigaos toolchain using `cmake -S . -B build` and
`cmake --build build`. Includes the `IntelGfxInfo` display diagnostic.
Licensed under MPL-2.0. [Intel Kaby Lake register reference](https://www.intel.com/content/www/us/en/docs/graphics-for-linux/developer-reference/1-0/kaby-lake.html).
