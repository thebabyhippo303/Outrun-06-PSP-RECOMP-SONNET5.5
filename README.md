# Hunter × Hunter: Wonder Adventure · PSP to Linux

A native Linux x86-64 test port of the Japanese **NPJH-50624** release. The [Nimbus Lifter](https://github.com/thebabyhippo303/Nimbus-Lifter) translates your executable to C. This host links the resulting object with [hashi-lib](https://github.com/thebabyhippo303/hashi-lib) and [Eye of Providence](https://github.com/thebabyhippo303/eye-of-providence). You supply your own disc. No game assets or translated game code are distributed here.

**Verified so far** — boot, title, New Game, save and Continue across launches, Chapter 1 selection, the first forest, jumping up ledges and dashing. The host produces music and effect PCM. ALSA file capture verified stereo signal and volume scaling. Speaker output has not been assessed. Full progression, movies and multiplayer are unverified. Some imported services remain partial.

## Build and play

For the graphical launcher install Python 3 with PyGObject and GTK 3 (on Ubuntu, `python3-gi gir1.2-gtk-3.0`). Use a Linux x86-64 desktop with X11 or XWayland, Vulkan drivers, Git, Clang and Clang++ 20, make, CMake, Ninja, Python 3, curl, 7-Zip, Xvfb and xauth. Install development headers for X11, PNG, ALSA and FFmpeg (libavcodec, libavutil and libswresample). Eye of Providence has its own build dependencies.

```sh
git clone https://github.com/thebabyhippo303/HXH-WONDR-ADV-PSP-RECOMP-ASTRA-6.3.git
cd HXH-WONDR-ADV-PSP-RECOMP-ASTRA-6.3
scripts/launcher.sh "/path/to/Wonder Adventure.zip"
```

Choose your disc with **Browse**, click **Build** once, then **Play**. The cover is read directly from the local disc. You can adjust the nickname, sound, window, fullscreen, internal resolution and HUD before launching. Your selections persist under `work/`. **Controls** shows the keyboard layout.

For command-line use, run `scripts/build_all.sh "/path/to/game.iso"` once and `scripts/run.sh "/path/to/game.iso"` to play. You can pass a ZIP containing the original ISO to either command. The importer reads one ISO member, checks its full SHA-256 and stages it as `work/disc.iso`. It leaves existing discs alone. `scripts/check_disc.py` checks the volume size, UMD ID, encrypted EBOOT digest and file extents. The runner verifies the prepared ELF on every launch. Setup locates or fetches the separate compiler, I/O and renderer dependencies. A fresh renderer build takes time. With existing installations, set `NIMBUS_LIFTER` to Kit 07, `EOP_DIR` to a built public [astra-6.3](https://github.com/thebabyhippo303/eye-of-providence/tree/astra-6.3) tree and `HASHI_LIB` to a built checkout.

Executable preparation uses PPSSPP v2.0.1 externally in a temporary home. You may set `PPSSPP` to an existing AppRun or `HXH_ELF` to an already prepared, matching NPJH-50624 ELF. The executable is fixed-address. The native game runs without PPSSPP. Rebuild with `scripts/build_all.sh ISO --force`.

## Practice

**Play** opens the game normally. **Practice** offers the forest path, running jump, fishing rod, pressure plate and the route beyond the barrier. Choose a lesson to start a separate session. The host runs the game from boot with recorded controller input at high speed. Take over when **YOUR TURN** appears. The fast section runs muted at 1× and switches to your chosen scale just before handoff.

Practice saves and logs are separate from the regular story. Look under `work/practice/session-*`. Each launch starts fresh. The game supplies every scene and runs its own logic throughout the replay.

## Controls

The optional SDL3 runtime enables hot-plugged controllers. Use the left stick to move and aim. The D-pad maps to the PSP D-pad. The four face buttons map by position. East confirms, south jumps or goes back, and the shoulder buttons act as L and R. Start and Back give Start and Select. Keyboard controls remain available. To use only the keyboard, disable Gamepad or pass `--no-gamepad`.

| Action | Keys |
|---|---|
| Move using the analog stick | I J K L |
| D-pad | Arrow keys |
| Circle · confirm | X |
| Cross · jump/back | Z or Space |
| Square / Triangle | A / S |
| L / R | Q / E |
| Start / Select | Enter / Backspace |
| HUD / resolution / fullscreen | F1 / F2 / F11 |
| Pause / resume | P or Pause |
| Mute / volume down / up | M / [ / ] |
| Quit | Escape |

The game pauses on loss of focus by default. Disable **Pause when inactive** or use `--background-play` to keep it running. Set the starting volume with the launcher slider or `--volume 0` through `--volume 100`. Turning off **Sound** or using `--no-audio` leaves the playback device closed. Runtime adjustments last until exit.

For a first run press X at the autosave notice, Enter at the title, then Up and X for NEW GAME. The nickname defaults to Nimbus. Pass `--nickname Astra` to set it (up to eight UTF-16 units). Use Left and X for **はい** (Yes) at the confirmation prompts. Select Story Mode, then Chapter 01. X advances dialogue. Hold E while moving to dash. In the fishing-rod tutorial, Down equips the rod, S lets you aim with I/J/K/L, and S casts.

The default save is in `work/memstick/memstick/SAVEDATA/NPJH50624DAT0/DATA.BIN`. Save writes use a same-directory temporary file and atomic rename. On filesystems with hard links, an overwrite keeps the last same-sized file beside it as `DATA.BIN.bak`. Stop the game before restoring a backup.

## Replay the first area

Run `python3 tests/replay.py "/path/to/game.iso"` after the build. The script creates an isolated save root, starts a story, climbs two ledges, runs across the gap, swings across the next valley with the rod, lowers the stone barrier, then checks a save overwrite and a Continue in separate processes. It uses ALSA's null output. It requires a filesystem with hard links for the backup check. Local screenshots and logs go under `work/replay-*`. Inspect the running jump at field 8290, the CLEAR banner at 8500, the rod lock at 9820, the swing at 9970, the landing confirmation at 11220, the pressure plate at 12270, the falling barrier at 12430 and the reloaded chapter at 2700. The counter checks alone cannot tell you what is on screen.

### Input files

The host reads the Nimbus single-player PSP text format. Use `--record-input work/first.input` to record your own play. Choose a new filename for each recording. Replay with `--input work/first.input` using the same game settings and initial save state. The replay script above creates separate files for story, overwrite and Continue. To protect existing saves, point `--memstick` at a new test directory when replaying a New Game sequence.

Each line is `FIELD BUTTONS [LENGTH [LX LY]]`. Length defaults to six fields. Use `+N` for a relative start, `+` to combine buttons and `0x0` to move the analog stick without a button. The neutral stick position is 128,128. For example, `150 CIRCLE 11` dismisses the first notice and `+1300 START 11` presses Start at field 1450. Live input resumes after the last scripted event. `--fast-until N` runs the intro uncapped and muted until field N.

## Performance

The compact F1 display shows the number of display fields with **new GE draws** per second, the field rate, average interval between drawing fields and the actual renderer readback size. Identical images drawn again by the game still count as draws. An unchanged display with no new GE commands reuses the last picture. The host still polls input and runs the game on those fields.

On a Core Ultra 7 155H laptop with Intel Arc graphics, the 2× forest route produced 1,050 drawing fields over 2,100 display fields in 35.00 seconds (30.00 draw FPS, 60.00 Hz). The seven five-second samples measured p95 draw intervals of 35.31–36.31 ms. This was a paced 1280×720 X11 window on Xvfb with a null ALSA device. It excludes boot, shader warmup and physical display scanout. Separate image tests confirmed 3840×2176 output at 8×. With the tagged renderer, the same paced X11 route at 8× internal resolution averaged **29.32 draw FPS** (1,050 drawing fields in 35.815 seconds). The slowest five-second gameplay segment averaged 27.26. The window stayed at 1280×720.

The [EOP astra-6.3 changes](https://github.com/thebabyhippo303/eye-of-providence/compare/v0.1.0...astra-6.3) reuse the PSP readback buffer and copy to the caller in one pass. With the HXH host at 718c03b, two alternating **uncapped, offscreen 8×** runs measured 23.62 and 24.22 draw FPS on v0.1.0 and 35.68 and 35.49 on the new readback path. This measures throughput on this machine. The game still targets 30 draw FPS. New installs fetch the tagged renderer. An explicitly selected existing v0.1.0 tree still works with the host fallback.

Use `python3 tests/benchmark.py /path/to/game.iso --scale 2` to repeat the timed window. `--force-refresh` submits every field for comparison. The command uses a private test save and starts the timer only after the tutorial has loaded.

## Timed development

Clock started on 2026-12-17 at 12:02:29 UTC. Comparison milestone is 200 minutes, the recorded time for [Ultimate Ninja Impact](https://github.com/thebabyhippo303/UNI-PSP-RECOMP-DEEPSEEK1217).

- **T+3 min** — Verified the supplied Japanese disc and compiled the static lift. Kit 07 reported 11,743 functions, 610,912 instructions and 238 imports.
- **T+10 min** — Reached the Japanese title screen. Implemented fixed pools, extended stacks, blocking mailbox receive, mutex callbacks and Audio Output2 timing.
- **T+15 min** — Verified NEW GAME selection, nickname flow, 1,024-frame ATRAC3 packet decoding and nonzero stereo output.
- **T+20 min** — Enabled the renderer's live display-list semantics, fixing invalid GE addresses in the first 3D area. Verified running and jumping. One scripted 8,500-field run recorded 8,500 submitted frames, 8,499 readbacks, zero rejected submissions, zero unsupported GE records, zero memory faults and zero list errors. These are diagnostic counts, not a gameplay frame rate.
- **T+24 min** — A fresh checkout of 0086cc8 built from the ISO using prebuilt dependencies and reproduced the original ELF and compiled object hashes. Continue loaded the 17,408-byte save into Story Mode.
- **T+28 min** — Verified a Japanese nickname in the written data, overwrote a test slot, compared its backup byte-for-byte to the previous file and reloaded into Chapter 01 in a new process.
- **T+30 min** — Cleared the running-jump lesson and reached the fishing-rod explanation. The 9,100-field replay and both save checks passed at T+31 min.
- **T+33 min** — Imported the original ZIP, confirmed the resulting ISO was byte-identical and rebuilt the host. A truncated test copy was rejected.
- **T+40 min** — Built and launched through the GTK interface. Verified the keyboard and changing between fullscreen and windowed mode on a separate X11 display. F2 stepped through all six internal resolutions on the title screen.
- **T+46 min** — Confirmed 8× forest capture dimensions. The optimized route avoided 4,582 repeated submissions in 9,100 fields. The 14 matching forest checkpoints from the earlier route were byte-identical.
- **T+47 min** — Completed a paced windowed measurement from fields 7,001 through 9,100.
- **T+57 min** — Published tagged PSP improvements to Eye of Providence. All 63 EOP tests passed with GPU testing enabled. The comparison retained all 27 sampled 1× pictures and all seven resolution-switch captures, including 8×.
- **T+59 min** — Verified the tagged build and timed the 8× route in an X11 window.
- **T+67–70 min** — Locked onto the branch, swung across the ravine and jumped onto the opposite ledge. Tested the SDL3 input bridge using a virtual gamepad. Physical controllers remain unverified.
- **T+74 min** — Lowered the stone barrier using the first pressure plate. Captured 110.71 seconds of 44.1 kHz stereo from the game through the ALSA file device.
- **T+79 min** — Checked all 1,040,384 samples from a shorter capture at half volume against the full-volume output. Verified manual pause and loss of focus resume on the same field.
- **T+84 min** — Recorded and replayed the rod crossing. All 86 controller events and seven sampled PNGs matched the original run.
- **T+91 min** — Verified the Practice button, separate save and live keyboard control. At the rod checkpoint, equipped, locked onto the branch and swung using live input.

## License and credits

Host, scripts and tools are GPL-3.0-or-later, following the Nimbus reference ports. See [provenance](PROVENANCE.md). External software and game content retain their respective terms.
