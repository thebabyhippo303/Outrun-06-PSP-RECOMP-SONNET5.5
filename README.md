# OutRun 2006: Coast 2 Coast · PSP to Linux

> Sonnet 5.5 handed nimbus tools, its textbook, our UNI repo, and then tasked to make a recomp. Pre-release. GPL v3 for our contributions, feel free to use what you wish but official tooling will be in their own repos. This is largely Sonnet's interpretation when handed a few of our references.

A native Linux x86-64 test port of the US **ULUS-10064** release. The [Nimbus Lifter](https://github.com/thebabyhippo303/Nimbus-Lifter) translates your executable to C. This host links the resulting object with [hashi-lib](https://github.com/thebabyhippo303/hashi-lib) and [Eye of Providence](https://github.com/thebabyhippo303/eye-of-providence) (astra-6.3 plus one texture fix). You supply your own disc. The repository includes no disc image, extracted game files or translated game code. Single player only.

[Build and play](#build-and-play) · [Launcher](#launcher) · [Controls](#controls) · [Boot smoke test](#boot-smoke-test)

## Just Drive gameplay

<p align="center">
  <a href="docs/screenshots/countdown.png"><img src="docs/screenshots/countdown.png" width="49%" alt="The convertible pulls up to the grid during the Just Drive countdown"></a>
  <a href="docs/screenshots/start-line.png"><img src="docs/screenshots/start-line.png" width="49%" alt="The green Ferrari leaves the start line as the Go signal appears"></a>
  <br>
  <a href="docs/screenshots/waterfront.png"><img src="docs/screenshots/waterfront.png" width="49%" alt="The car reaches 171 km/h on the first waterfront bend"></a>
  <a href="docs/screenshots/slipstream.png"><img src="docs/screenshots/slipstream.png" width="49%" alt="Slipstream appears as the Ferrari closes in on traffic in Stage 1"></a>
</p>

These Stage 1 screenshots came directly from the Linux port at **2× resolution (960 × 544)**. The sky renders black and some highlights appear washed out in this build. Select a screenshot to open it at full size.

For this run we chose **Continue without saving**, created a license with the default name, selected **Done**, then chose **Just Drive**. Hold **Cross** (`Z` or `Space`) to accelerate.

**Verified so far** — boot through the SEGA, DemonWare and Namco-style logo screens with correct pictures, the H.264 / ATRAC3plus intro movie player, the title screen (PRESS START), memory-stick and savedata checks, and saves created on an empty memory stick. The no-save route reached Stage 1 and the passing challenge. A full race, save reloads, movie picture quality and speaker output remain unverified. Multiplayer and ad hoc play are not implemented. Some imported services remain partial.

## Build and play

For the graphical launcher install Python 3 with PyGObject and GTK 3 (on Ubuntu, `python3-gi gir1.2-gtk-3.0`). Use a Linux x86-64 desktop with X11 or XWayland, Vulkan drivers, Git, Clang and Clang++ 20, make, CMake, Ninja, Python 3, patch, curl, 7-Zip, Xvfb and xauth. Install development headers for X11, PNG, ALSA and FFmpeg (libavcodec, libavutil and libswresample). Eye of Providence has its own build dependencies.

```sh
git clone https://github.com/thebabyhippo303/Outrun-06-PSP-RECOMP-SONNET5.5.git
cd Outrun-06-PSP-RECOMP-SONNET5.5
scripts/launcher.sh "/path/to/OutRun 2006_ Coast 2 Coast.zip"
```

### Launcher

![The OutRun 2006 GTK launcher with the disc verified, 2× resolution selected and Play enabled](docs/screenshots/launcher.png)

Choose your disc with **Browse**, click **Build** once, then **Play**. The cover is read directly from the local disc. You can adjust sound, window, fullscreen, internal resolution and HUD before launching. Your selections persist under `work/`. **Controls** shows the keyboard layout.

For command-line use, run `scripts/build_all.sh "/path/to/game.iso"` once and `scripts/run.sh "/path/to/game.iso"` to play. You can pass a ZIP or a 7z archive containing the original ISO to either command. The archive type is detected from its first bytes, not its extension: the common download is a 7-Zip file named `.zip`. The importer reads one ISO member, checks its full SHA-256 and stages it as `work/disc.iso`. It leaves existing discs alone. `scripts/check_disc.py` checks the volume size, UMD ID, BOOT.BIN and EBOOT.BIN digests and file extents. The runner verifies the prepared ELF on every launch. Setup locates or fetches the separate compiler, I/O and renderer dependencies. A fresh renderer build takes time. With existing installations, set `NIMBUS_LIFTER` to Kit 07, `EOP_DIR` to an [astra-6.3](https://github.com/thebabyhippo303/eye-of-providence/tree/astra-6.3) checkout (`tools/eop.path` is honoured too) and `HASHI_LIB` to a built checkout.

Executable preparation needs no emulator. `PSP_GAME/SYSDIR/BOOT.BIN` is a plain relocatable PRX. The build extracts it, relocates it to the fixed address 0x08804000 with the kit's own relocator, checks the result against its SHA-256 and writes `work/ULUS10064.elf`. The lifter then runs on that ELF with the profile in `lifter/`. A small patch to a private copy of Kit 07 (`lifter/kit07-code-inside-stub-range.patch`, applied by `scripts/patch_kit.sh`) lets it lift one code section that sits between import stubs. The original kit is never modified. Rebuild with `scripts/build_all.sh ISO --force`.

The renderer library links the same texture decoder as the host. `scripts/build_eop.sh` verifies that the checkout is the pinned astra-6.3 commit, copies `host/eop/tex_decode.c` over `runtime/nimbus-psp-hle/src/ge/tex_decode.c` (the fix to the PSP DXT block layout) and builds the library.

## Controls

The optional SDL3 runtime enables hot-plugged controllers. Use the left stick to steer. The D-pad maps to the PSP D-pad. The four face buttons map by position. East is Circle, south is Cross, and the shoulder buttons act as L and R. Start and Back give Start and Select. Keyboard controls remain available. To use only the keyboard, disable Gamepad or pass `--no-gamepad`. As in the PSP original: Cross accelerates and Square brakes. What the other buttons do in each menu or mode follows the game.

| Action | Keys |
|---|---|
| Steer using the analog stick | I J K L |
| D-pad | Arrow keys |
| Circle · confirm | X |
| Cross · accelerate | Z or Space |
| Square · brake / Triangle | A / S |
| L / R | Q / E |
| Start / Select | Enter / Backspace |
| HUD / resolution / fullscreen | F1 / F2 / F11 |
| Pause / resume | P or Pause |
| Mute / volume down / up | M / [ / ] |
| Quit | Escape |

The game pauses on loss of focus by default. Disable **Pause when inactive** or use `--background-play` to keep it running. Set the starting volume with the launcher slider or `--volume 0` through `--volume 100`. Turning off **Sound** or using `--no-audio` leaves the playback device closed. Runtime adjustments last until exit.

The default save is in `work/memstick/memstick/SAVEDATA/ULUS100640000`. Stop the game before copying or restoring a save.

## Boot smoke test

Run `python3 tests/replay.py "/path/to/game.iso"` after the build. The script starts the game headless on a blank, isolated memory stick, presses Start at a few fixed fields (`tools/routes.py`), uses ALSA's null output and checks the run counters (zero refused submissions, unsupported GE records, memory faults and list errors). Pass `--shots 1500,3000` to keep PNGs of those display fields under `work/replay-*`. The counters alone cannot tell you what is on screen: look at the images.

### Input files

The host reads the Nimbus single-player PSP text format. Use `--record-input work/first.input` to record your own play. Choose a new filename for each recording. Replay with `--input work/first.input` using the same game settings and initial save state. To protect existing saves, point `--memstick` at a new test directory when replaying.

Each line is `FIELD BUTTONS [LENGTH [LX LY]]`. Length defaults to six fields. Use `+N` for a relative start, `+` to combine buttons and `0x0` to move the analog stick without a button. The neutral stick position is 128,128. For example, `600 START 11` presses Start at field 600. Live input resumes after the last scripted event. `--fast-until N` runs the intro uncapped and muted until field N.

## Performance

No performance figures have been measured for this port. The F1 display shows the number of display fields with new GE draws per second, the field rate and the actual renderer readback size. An unchanged display with no new GE commands reuses the last picture.

## Timed development

Clock started on 2026-12-17 at 07:35:53 local time. Times below are minutes since then.

- **T+0 min** — Start.
- **T+10 min** — First lift of BOOT.BIN: 7,865 functions, 541,182 instructions, 0 unsupported, 14 seconds. First native boot.
- **T+14 min** — The renderer showed the correct SEGA logo after fixing the PSP DXT1 block layout and endpoint colours.
- **T+20 min** — sceMpeg and scePsmf movie player (FFmpeg H.264 and ATRAC3plus).
- **T+30 min** — Title screen. Memory-stick devctl and the savedata FILES, MAKEDATA and WRITEDATA modes.

## License and credits

Host, scripts and tools are GPL-3.0-or-later, following the Nimbus reference ports. See [provenance](PROVENANCE.md). The host adapts our Ultimate Ninja Impact, Ben 10, Ratatouille and Hunter x Hunter hosts. It uses Nimbus Lifter Kit 07, hashi-lib and Eye of Providence astra-6.3 with the DXT patch. PPSSPP v2.0.1 served only as an external oracle for reference pictures and is not needed to build. Ridge Racer 2 Nimbus 2.4 sources were read as a reference for the sceMpeg ring-buffer and access-unit design and the savedata FILES layout, but no code was copied: the mpeg and savedata code here is original. External software and game content retain their respective terms.
