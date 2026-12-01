# intelgfx.card

AmigaOS Picasso96 driver for the Intel UHD Graphics 620 (`8086:5917`).
The internal eDP panel runs at its firmware-selected native timing in RGB565 or
32-bit direct colour. Picasso96 handles drawing in software.

Install `intelgfx.card` in `LIBS:Picasso96/`, set `BOARDTYPE=intelgfx` on a
Picasso96 monitor in `DEVS:Monitors/`, and select the UHD620 mode in ScreenMode
preferences. Requires `pcie.library` 2.0 or later.

The driver reads the eDP panel's EDID and publishes it as `ENV:P96-UHD620-<unit>.edid`.
`P96Modes LIST BOARD=UHD620` reads it automatically. To generate a mode for an
existing UHD620 profile, specify the active panel timing and a depth of 16 or 32.
For a 1920×1080 panel running at 60 Hz, use the following command.
[P96Modes source](https://github.com/MBeijer/Emu68-tools/tree/feature/wip/P96Modes)

```text
P96Modes DEVS:Picasso96Settings RAM:Picasso96Settings.new 1920 1080 16 BOARD=UHD620 HZ=60
```

Build with the m68k-amigaos toolchain using `cmake -S . -B build` and
`cmake --build build`. Includes the `IntelGfxInfo` display diagnostic.
Licensed under MPL-2.0. [Intel Kaby Lake register reference](https://www.intel.com/content/www/us/en/docs/graphics-for-linux/developer-reference/1-0/kaby-lake.html).
