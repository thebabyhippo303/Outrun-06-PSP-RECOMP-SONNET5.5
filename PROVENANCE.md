# Source and data

The Linux host adapts our [Ultimate Ninja Impact](https://github.com/thebabyhippo303/UNI-PSP-RECOMP-DEEPSEEK1217), [Ben 10](https://github.com/thebabyhippo303/Ben10-UA-DSF1217) and [Ratatouille](https://github.com/thebabyhippo303/Ratatouille-PSP-Recomp-Ember1.1) work. The source started with the Ratatouille host, import generator and GTK launcher. The launcher reads the cover from the selected disc in memory. It uses the Ben 10 fixed-pool allocator, UNI display controls and game-specific additions for Wonder Adventure. The source license is GPL-3.0-or-later.

[Nimbus Lifter](https://github.com/thebabyhippo303/Nimbus-Lifter) translates the executable locally. [hashi-lib](https://github.com/thebabyhippo303/hashi-lib) provides disc and memory-stick I/O. [Eye of Providence](https://github.com/thebabyhippo303/eye-of-providence) [astra-6.3](https://github.com/thebabyhippo303/eye-of-providence/tree/astra-6.3), derived from v0.1.0, supplies the graphics backend and GE decoder. These separate projects retain their respective licenses.

PPSSPP v2.0.1 is used as an external input preparation tool. The native host links the local Kit 07 object and has no PPSSPP runtime dependency. The generated imports, compiled programs and game media stay local. No affiliation with the game's publishers or rights holders is implied.

Wonder Adventure uses PSP low-level ATRAC3. This port uses the system FFmpeg decoder and resampler through their public development headers. The inherited high-level audio helper now selects the codec by PSP format. No codec binaries are bundled.

The local preparation path uses the PPSSPP v2.0.1 Linux AppImage from its official release, pinned by SHA-256. This is a preparation dependency only.

The controller adapter uses the existing Nimbus PSP input engine in Eye of Providence's `renderer/base/native/sagas/psp_input.hpp`. Only the standard PSP controls are enabled for this title. SDL3 is loaded at runtime when available. The EOP header carries its own GPL-3.0-only notice.
