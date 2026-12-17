# Source and data

The Linux host adapts our [Ultimate Ninja Impact](https://github.com/thebabyhippo303/UNI-PSP-RECOMP-DEEPSEEK1217), [Ben 10](https://github.com/thebabyhippo303/Ben10-UA-DSF1217), [Ratatouille](https://github.com/thebabyhippo303/Ratatouille-PSP-Recomp-Ember1.1) and Hunter x Hunter work. The source started with the Hunter x Hunter host, import generator and GTK launcher, which in turn came from the Ratatouille host. The launcher reads the cover from the selected disc in memory. It uses the Ben 10 fixed-pool allocator and UNI display controls. The source license is GPL-3.0-or-later.

The PSP DXT texture block layout fix (`host/eop/tex_decode.c`), the semaphore hand-off, the savedata code (FILES, MAKEDATA and WRITEDATA modes), the memory-stick devctl handling and the sceMpeg and scePsmf movie player (`host/mpeg.c`) are original to this port.

[Nimbus Lifter](https://github.com/thebabyhippo303/Nimbus-Lifter) Kit 07 translates the executable locally. A private copy of the kit receives the small patch in `lifter/`; the original is never modified. [hashi-lib](https://github.com/thebabyhippo303/hashi-lib) provides disc and memory-stick I/O. [Eye of Providence](https://github.com/thebabyhippo303/eye-of-providence) [astra-6.3](https://github.com/thebabyhippo303/eye-of-providence/tree/astra-6.3), derived from v0.1.0, supplies the graphics backend and GE decoder. This port adds one change to it, the PSP DXT block layout in `runtime/nimbus-psp-hle/src/ge/tex_decode.c`, copied from `host/eop/tex_decode.c` by `scripts/build_eop.sh` onto the pinned checkout. These separate projects retain their respective licenses.

PPSSPP v2.0.1 was used only as an external oracle for reference pictures during bring-up. It is not needed to build or run this port, and it prepares no input: `BOOT.BIN` is relocated by the kit's own tool. The native host links the local Kit 07 object and has no PPSSPP runtime dependency. The generated imports, compiled programs and game media stay local. No affiliation with the game's publishers or rights holders is implied.

Ridge Racer 2 Nimbus 2.4 sources were read as a reference for the sceMpeg ring-buffer and access-unit design and for the savedata FILES layout. No code was copied from them. The mpeg and savedata code here is original.

OutRun 2006: Coast 2 Coast uses H.264 movies and ATRAC3plus audio. This port uses the system FFmpeg decoders and resampler through their public development headers. No codec binaries are bundled.

The only game identity data recorded here is the one disc image and executables this port was built against, so the build can reject anything else:

| Item | Size in bytes | SHA-256 |
|---|---|---|
| Disc image (USA, UMD_DATA.BIN id ULUS-10064) | 634,781,696 | `380bac2d6f03f9bf0f967d542db202f9acb21896fd2014eefdc947cae540428e` |
| `PSP_GAME/SYSDIR/BOOT.BIN` (plain relocatable PRX) | 3,898,568 | `ed52ee300304b821541b21be27b6c73b3d2d400ef2fb7d590ebdadab24a3706f` |
| `PSP_GAME/SYSDIR/EBOOT.BIN` (encrypted, checked only) | 3,898,912 | `cf256c099aa66d3aa82e98076af4f8426d403f0c5db6ad3aab1309f703df1137` |
| `work/ULUS10064.elf` (BOOT.BIN relocated to 0x08804000) | — | `02c1c502c7e01819c248327c38a0cd29cdbebda8f9d7f250e2e853890e7e2aaa` |

`PSP_GAME/USRDIR/ALL.PSP` is checked by size only (584,046,592 bytes).

The controller adapter uses the existing Nimbus PSP input engine in Eye of Providence's `renderer/base/native/sagas/psp_input.hpp`. Only the standard PSP controls are enabled for this title. SDL3 is loaded at runtime when available. The EOP header carries its own GPL-3.0-only notice.
