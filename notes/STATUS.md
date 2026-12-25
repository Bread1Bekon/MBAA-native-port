# MBAACC native port — status

Goal: native Nintendo Switch build of the user's own Steam copy of MBAACC (offline versus + training,
maybe arcade; no netplay). Nothing here contains game code or assets: everything is generated locally
from `game/MBAA.exe` (symlink to the Steam install) and runs against the user's own data files.

## Layout
- `runtime/`      HLE replacement for Win32 / Direct3D 9 / D3DX / DirectSound / DirectInput / Steam (C, SDL2 + OpenGL 3.3 core).
                  "Dual-mode clean": see the rules at the top of `runtime/guest.h`.
- `tools/recomp/` `analyze.py` (code discovery from the relocation table) and `emit.py` (x86 -> C translator).
- `recomp_rt/`    runtime for the recompiled code: `cpu.h` (CPU state + helper semantics), `rt.c` (dispatch, HLE bridge,
                  guest callbacks, threads), `gheap.c` (guest address space + heap for 64-bit builds).
- `gen/`          generated C (not committed; `make gen`).
- `gamedir/`      shadow game directory the port runs in (archives are symlinks, save folders are copies).
- `sysroot/`, `sysroot64/`, `tools/mingw/`  dev headers/libs unpacked locally (no root on this machine).

## Build targets (all on Linux)
| target       | what                                                                                   |
|--------------|----------------------------------------------------------------------------------------|
| `make mbaa`      | NATIVE: 32-bit process, original x86 executed directly. Fastest way to develop/debug the HLE layer (gdb works). |
| `make mbaa_rc32` | 32-bit process, recompiled C instead of the x86. Isolates recompiler bugs from 64-bit issues. |
| `make mbaa64`    | 64-bit, guest memory at `gbase`, recompiled C. Same shape as the Switch build.        |
Run with `MBAA_HIDDEN=1 MBAA_TRACE=1 timeout 40 ./mbaa 2> log` — the HLE call trace is the oracle: the three builds
must produce the same trace (pointer values / heap-size rounding aside).

## Recompiler facts
- 407,522 instructions, 7,363 functions, 283 jump tables; 54 instructions left as runtime traps (SSSE3/SSE4 paths the
  CRT never takes because our CPUID reports SSE2 only, segment-register moves, fnsave/frstor).
- All registers/flags live in `CPU`; flags are computed only where a liveness analysis needs them.
- Guest stack is faithful (return addresses pushed); host call/return mirrors guest call/ret. C++ exceptions / SEH
  unwinding / longjmp are NOT supported (RaiseException and RtlUnwind abort) — not needed so far.
- x87 is emulated on doubles, rounding to float when the control word selects 24-bit precision (what D3D9 sets).
- Must be compiled with `-ffp-contract=off` (no FMA fusion on ARM).

## Where things stand
See the end of this file for the dated log.

## Switch build
```
make gen                                   # on the host: regenerate gen/ from game/MBAA.exe
docker run --rm -u $(id -u):$(id -g) -v "$PWD":/src -w /src devkitpro/devkita64 make -f Makefile.switch -j4
```
produces `mbaa.nro` (official devkitPro container; nothing is installed on the host). The .nro contains code
translated from the user's own MBAA.exe — it is for personal use and must not be distributed.
Expected on the SD card: `sdmc:/switch/mbaacc/` with MBAA.exe, 0000.p–0008.p, dat/, Movie/, System/, ReplayVS/, RepDummy/.
Log goes to `sdmc:/switch/mbaacc/port_log.txt`. Must be started in application mode (title override), not the album applet.

Known Switch TODOs (none of these have been run on hardware or an emulator yet):
- call `gladLoadGL()` after the GL context is created (`runtime/hle_d3d9.c`, under `#ifdef __SWITCH__`)
- `iconv` is stubbed (`recomp_rt/nx_compat.c`): Shift-JIS text is not converted
- time-zone offset is 0; guest memory is one 1 GiB block from the libnx heap (shrinks in 128 MiB steps if unavailable)
- default pad → DirectInput button mapping and the game's key config need checking on the device

## Log
### 2026-12-19 (first session)
- Native loader runs the unmodified exe through CRT startup, Steam stub, window creation, DirectInput, archive
  loading, config, D3D9 `CreateDevice`.
- Recompiler: all three Linux builds produce the same 116,758-call HLE trace up to the first unimplemented
  renderer call (`IDirect3DDevice9::GetBackBuffer`). Differences are limited to pointer values and heap-size rounding.
- `mbaa.nro` cross-compiles and links for Switch (AArch64) — untested.
- In progress: D3D9 → OpenGL renderer (the game draws everything through one batched `DrawIndexedPrimitiveUP`
  path + `ID3DXEffect`; see the notes in the report sections below once written).

### Findings worth keeping
- The game logic/render loop runs on a second thread (start 0x438cc0); the main thread only pumps messages.
  The D3D device is created on the main thread → the GL context must be handed to the game thread.
- Every archive read spawns a short-lived thread (0x46b770): per-thread allocations must be freed (done).
- The game passes cdecl functions where stdcall callbacks are expected (dialog proc 0x4f0990, thread proc 0x46b770):
  callbacks restore ESP afterwards.
- `CreateDevice` is called without `D3DCREATE_FPU_PRESERVE` → x87 runs in 24-bit precision; emulated accordingly.
- The adapter is reported as NVIDIA on purpose: the game has a special path for ATI vendor id 0x1002.
- CRT `memcpy`/`memmove` use jump tables indexed from 1 and with negative indices (handled in `analyze.py`).

### Suggested next steps (in order)
1. Finish the renderer until title → menu → character select → match render correctly on `./mbaa`, then on `./mbaa64`.
2. Glyph rasterisation for `GetGlyphOutlineA` / `ID3DXFont` (stb_truetype-style; on Switch use the system shared font).
3. Instruction-level differential tester for the recompiler (run each distinct instruction shape natively and through
   the emitted C in the 32-bit build, compare registers/flags/memory) — gameplay float code is not yet exercised.
4. Replay-based check: play a replay from `ReplayVS/` on the original (under Wine/Proton) and on the port and compare.
5. First hardware run of `mbaa.nro`; then performance work in `emit.py` (fuse cmp+jcc, keep hot registers local).

### 2026-12-19 (later) — renderer in, matches playable on Linux
- D3D9 → OpenGL 3.3 renderer (`runtime/gfx_draw.c`, `gfx_res.c`, `gfx_image.c`, `hle_d3dx9_fx.c`): logos, title, main menu,
  versus + training character select, stage select and matches render on all three Linux builds. Verified by eye on
  `mbaa64` (versus match, frame 5050). `mbaa.nro` rebuilt with the renderer (still never run on a Switch).
- Effects are matched by FNV-1a hash of their HLSL source and hand-translated to GLSL (8 files; 3 seen in use so far,
  the bloom/mono/fade/noise/sakura ones are translated but not yet observed on screen). Unknown effects abort by design.
- Each thread that issues D3D calls gets its own shared GL context, serialised by a mutex with fence hand-off
  (render thread 0x438cc0, loader thread 0x467410, main thread). This is the part most likely to need changes on
  Switch's mesa — if shared contexts misbehave there, funnel all GL onto one thread instead.
- Default keyboard bindings (DIK table at 0x5b4d40; down, up, left, right, A, B, C, D, + two more):
  P1 = S W A D / U I O J / L Tab;  P2 = arrows / keypad 7 8 9 4 / keypad 6 Enter.
- Automated run to a versus match with screenshots (frame = Present count):
  `MBAA_DUMP_DIR=/some/dir MBAA_KEYS="1500:U,1700:S,1800:U,2000:U,2300:U,2500:U,2700:Keypad 7,2800:Keypad 7,2900:Keypad 7,3100:U,3300:U,3500:U" MBAA_SHOT_FRAMES="1350,2400,5050" MBAA_EXIT_FRAME=5101 MBAA_HIDDEN=1 MBAA_AUDIO=none ./mbaa64`
  Other debug switches: `MBAA_SHOT_EVERY=N`, `MBAA_GFXLOG=1`, `MBAA_DRAWLOG=<frame>`, `MBAA_TRACE=1`.
- Still missing: GDI glyph rasterisation (`runtime/hle_gdi32.c` returns blank glyphs → e.g. the main menu "Information"
  panel is empty), `ID3DXFont::DrawTextA` (no-op, never called so far), movie playback, arcade mode untested,
  sound and real controller input never checked by a person, no gameplay-accuracy check against the original yet.

### 2026-12-19 — first hardware run and fixes
- First run on a Switch (Atmosphère, files in `sdmc:/switch/mbaacc/`): got through CRT start, Steam stub, window creation,
  then `[FATAL] iconv_open(UTF-8 <- CP932)`. Fix: CP932 is now converted with an embedded table
  (`runtime/cp932_table.h`, generated from Python's codec) on every platform; iconv is no longer used.
- EGL (Switch) refuses a second context on the window surface while another thread has it bound
  (reproduce on Linux with `SDL_VIDEO_X11_FORCE_EGL=1`). The renderer now has ONE GL context handed between threads
  (`gfx_enter`/`gfx_leave`/`gfx_idle` in `runtime/gfx_draw.c`): the presenting thread keeps it, other threads take it per
  call; it is released before blocking in Sleep/WaitFor*/EnterCriticalSection. Always test with the EGL variable set.
- Switch input: pads are presented as the game's default keyboard keys (`nx_pad_keys` in `recomp_rt/nx_compat.c`):
  d-pad/sticks = directions, Y X A B = game A B C D, L/R = key slot 8 ("L"), Plus/ZR = key slot 9 (Tab).
  Player 2 = second controller. DirectInput joysticks and XInput are hidden on Switch.
- Switch diagnostics: `port_log.txt` is synced about once a second; crashes are caught by `__libnx_exception_handler`
  and logged as module offsets (resolve with `aarch64-none-elf-addr2line -e build/deployed/<name>.elf <offset>` in the
  devkitPro container) plus guest registers and the guest call chain. Each deployed .nro is kept with its .elf in
  `build/deployed/`.
- Verified on Linux before deploying: scripted versus route on `mbaa64` with EGL and a 256 KiB main-thread stack.
- Second hardware run: `[FATAL] cannot allocate guest memory` — almost certainly started in applet mode (the first run
  got 1024 MiB). The port now logs the applet type and heap size, shows an on-screen message when the heap is under
  900 MiB, and takes 512 MiB of guest space when the heap is under 2 GiB (measured guest heap peak in a match: 210 MiB).
- Switch controls are read from `sdmc:/switch/mbaacc/controls.txt` (created with defaults): Y X A B = A B C D,
  R = A+B, ZR = B+C, L = A+D, ZL = A+B+C, PLUS = FN1 (key slot 10, Tab), MINUS = QA (key slot 9, L). The shoulder
  defaults are a guess at the Type Lumina layout (could not be confirmed); the meaning of slots 9/10 is inferred from
  the label strings at file offset 0x181ec8 (A B C D QA FN1 FN2 A+B) and still needs checking in game.
- Third hardware run (application mode, heap 3169 MiB): reached CreateDevice, then a call through a null pointer: `glGetString` was used before `gladLoadGL()`. Fixed (loader call moved first). Crash-report module base now uses `_start`.
- Fourth hardware run: GL 4.3 (Mesa 20.1.0-rc3, NV120) came up, effects and textures loaded, then `pthread_create failed`: the game starts one thread per archive read (879 on the route to a match) and newlib on Switch has no detached threads. Guest threads are now joinable and reaped by the next CreateThread; TEB/CPU/guest stack are freed explicitly at thread exit instead of relying on key destructors.

### 2026-12-19 — it runs on the Switch; tuning and remote loop
- Fifth hardware run: the game boots, menus and battle work. Reported problems: low frame rate in character select and
  in battle; menu confirm/cancel landed on Y/X.
- Game mode variable: 0x5b391c (also 0x5b6c54, 0x5ca9b4): 3 opening, 2 title, 25 main menu, 20 character select,
  1 in a match (found by diffing memory dumps, `MBAA_MEMDUMP="f1,f2,.."`). Used to switch between the `MENU.` layout
  (Switch A/B = confirm/cancel) and the match layout in `controls.txt`.
- Profiling: `MBAA_PROF=<file>` + `tools/prof_report.py` (PC sampling, Linux), `MBAA_HLEPROF=1` (per-call time
  accounting, always on for Switch; `[prof]` lines every 300 frames). On Linux a match frame is ~41 draws, the game
  busy-waits on QueryPerformanceCounter (~550 calls/frame) for frame pacing, and guest code is a small share.
- Suspected cause of the low frame rate (unconfirmed until measured on the console): libnx starts all threads on one
  core. The render thread is now put on core 1 and the game's worker threads on cores 0/2 (`nx_thread_role`).
- Remote loop (in progress): Switch at 192.168.1.68. `tools/nx_remote.py` drives sys-botbase (v2.5 zip kept in
  `tools/switch-sysmodules/`, installs to `atmosphere/contents/430000000000000B`, needs a reboot); builds are pushed
  with nxlink from the devkitPro container (`--network host`); when started by nxlink the port streams its log to the PC.
- Log of the working run: frame intervals of 35–48 ms coincide with texture loading (character select, match start);
  16.7–17.5 ms otherwise. On Linux the loader thread caused up to 28,000 GL context hand-offs per 300 frames.
  Fix: resource methods (`gfx_res.c`, `hle_d3dx9.c`) enter with `GFX_ENTER_LAZY` (lock only on non-presenting threads);
  GL objects are created on first use (`gfx_tex_gl`), uploads are deferred through the dirty bits (`gfx_tex_changed`),
  deletions are queued until Present (`gfx_res_drain`). Hand-offs in the same stretch: 60. The gfx lock is now a plain
  mutex made re-entrant by a per-thread depth counter, so waiting for the context releases it at any nesting depth.
  Hand-offs are reported per call site in the `gfx: GL context hand-offs` log line.
- Build 7 (deployed, with the .elf in `build/deployed/`) has all of the above; sys-botbase is on the card and needs
  a reboot of the console to load.


## 2026-12-19/20 — builds 8-11: pause menu, Arc Drive lag, exit, remote loop

Measured on the console unless stated otherwise. Build 11 is on the card (read back over MTP, identical to
`build/deployed/mbaacc-11.nro`).

**Fixed and checked on the console**
- Pause / training menu controls: `0x5c5134` is 1 while a match runs and 0 while its pause menu is open (found by
  diffing guest memory dumps across pause/unpause). `nx_pad_keys` now uses the match layout only when
  `0x5b391c == 1 && 0x5c5134 != 0`. Checked: A confirms, B cancels in the training menu.
  The pause button needs a press of ~0.2 s or longer from botbase (0.08 s clicks are sometimes missed).
- Arc Drive lag (user report). Slow-frame breakdown from the console before the fix: first use of an effect compiled
  its shader in the draw call (43 ms and 67 ms frames: `TecCharaDraw_Edge`, `BgPointBlur` twice because each effect
  instance compiled its own copy); then 4-5 new sprite textures per frame at ~1 ms creation + ~2 ms upload each
  (20-27 ms frames for ~20 frames). Fixes: programs are cached by GLSL source and all compiled in `D3DXCreateEffect`
  (`gfx_program_warm`); a new texture is created on first use with its pixels in the same `glTexImage2D` call
  (`tex_realize` consumes dirty levels; non-render-target textures are never created early); uploads are always
  deferred to first use (`gfx_tex_changed` only marks). Same inputs afterwards: 1 frame over 20 ms (25 ms, pacing)
  across two Arc Drives, 0 over 33 ms. Tested with Sion only; the user saw it with Akiha.
- Match loading froze for 10.6 s in one frame: `D3DXLoadSurfaceFromSurface` decoded the whole DXT sheet for every
  piece cut from it (1113 calls). Now decodes only the blocks the source rectangle touches; same-format copies are
  row memcpy. That call is ~10 us now.
- Log writes: stderr is fully buffered (64 KiB), flushed ~1/s by `nx_tick`; `DIE` flushes. Line-buffered logging to
  the SD card was what made `D3DXCreateTexture` cost 6 ms a call in build 7. Per-call texture log lines are limited.
- Per-draw work: only texture stages in use are bound, binds and the vertex layout are cached.
- EXIT GAME hung forever (also on Linux): the render thread ended holding the GL context, the main thread then waited
  for it in `ID3DXEffect::Release`. `gfx_thread_exit()` at guest thread end; the GL context is no longer destroyed at
  device release (surfaces are released after the device).

**Open**
- EXIT GAME on the console now ends the process, but the system shows "the software was closed because an error
  occurred" and returns to HOME. Same with `_exit` and with `svcExitProcess` (current). A clean return needs the
  applet exit protocol or stopping every thread before returning to hbloader; not done.
- Once in ~8 Linux runs (never reproduced): the game called `D3DXLoadSurfaceFromSurface` with a 512x1024 DXT5
  destination and a 256x256 ARGB source, rect 160x32, from `0x42e9d3`. The game never writes into compressed textures
  otherwise (checked with the "first copy into a compressed texture" log line), so this looks like a stale or reused
  surface handle (a race between loader and render thread), not a real conversion. It used to abort; it now
  re-encodes the touched blocks (`gfx_dxt_encode`, round-trip tested standalone) and logs once
  ("re-encoding into a compressed texture ..."). Root cause not found. If it is a stale handle, the same thing may be
  writing into uncompressed textures unnoticed.
- Remaining >20 ms frames in a match are pacing (game sleeps 8 ms + its own busy-wait), about 0-1 per 300 frames idle.
- Type Lumina's default button layout: still not looked up.

**Profiling added**
- `[slow]` line for every frame over 20 ms (max 12 per 300 frames): top five calls on the render thread plus GL
  sub-timers (texture creation, uploads, buffer uploads, draw calls, lock wait). `gfx: of the last 300 frames N took
  over 20 ms, M over 33 ms; longest X ms`. `MBAA_WATCH="addr,addr"` logs changes of guest u32s per frame.
  `MBAA_DXT_SLOW=1` forces compressed block copies through decode + re-encode (test aid; the route never hits it).

**Remote loop (works)**
- `tools/nx_hbmenu.sh IP` (from HOME with Type Lumina selected: hold R, A, A) -> `tools/nx_push.sh IP log [secs]`
  (checks by screenshot that hbmenu is showing, presses Y, runs nxlink from the devkitA64 container with
  `--network host`; the live log streams into the file) -> `tools/nx_wait_log.sh log text secs` ->
  `tools/nx_training.py IP` -> `tools/nx_arcdrive.py IP [shot]`. Chain them with `&&`.
- NetLoader stores the pushed file as `sdmc:/switch/mbaacc/mbaacc.nro`, so a push also installs the build.
- Never connect to port 28280 to "check" it (nc): NetLoader takes the probe for the transfer and fails with
  "Error getting name length".
- **Never send buttons without knowing what is on screen.** On 2026-12-19 a failed push was followed by the scripted
  presses anyway; the console was on HOME, and the presses launched the user's real Type Lumina and walked into its
  main menu (closed again from HOME; nothing was started in it). Check a screenshot or the port's log first.
- The user may pick the console up while a session is running (seen once: a different character was on screen).

## 2026-12-20 — builds 12-13: sound

User report: "audio breaks a bit in character select and at the start of the battle, when characters speak".
Three separate causes, all in `runtime/hle_dsound.c` (+ `nx_audio_thread()` in `recomp_rt/nx_compat.c`):

1. **No limiter in the mixer (all platforms).** Voices are mastered at full scale and play over the music; the sum
   reached 1.4-2.2x full scale and was hard-clipped. A Linux recording (`SDL_AUDIODRIVER=disk SDL_DISKAUDIOFILE=...`)
   showed clipping exactly in character select and the intro voices (runs of up to 21 clipped samples), none while
   idle in the fight. Fix: look-ahead peak limiter `dsound_limit()` (64-frame look-ahead, ceiling 0.98, 150 ms release;
   quiet signal passes bit-identical, 63 frames late). Not used in `dsound_manual_mix` mode (tools/test_av.c).
   Standalone test (scratch, not in the repo): never above the ceiling, never amplifies, returns to exact pass-through.
2. **Switch: buffer too small for SDL's backend.** SDL's audren backend (devkitPro/SDL `switch-sdl-2.28`,
   `src/audio/switch/SDL_switchaudio.c`) submits the next buffer only after it has seen the current one start playing,
   polling in 5 ms renderer frames. With 512 frames (11.6 ms) the voice ran dry between buffers: the device asked for
   40960 frames/s instead of 44100 (7% silence, all the time). With 1024 frames: 44030-44234 frames/s. Switch only;
   Linux keeps 512.
3. **Switch: SDL left the audio thread at priority 59** (lowest; no preferred core). Horizon does not time-slice, so busy
   loader threads could starve it. Now priority 40, cores 0-2 (both calls return 0 under title override).

Mixer report every 300 frames ("dsound: N mixer calls (F frames/s), L late; ... mix peak, limiter active, clipped").
F well under 44100 = gaps; `late` = callback gap over 1.5 buffers. `MBAA_SNDLOG=1` logs Play calls and Locks of playing
buffers. Music = one 6 s looping 44.1 kHz stereo buffer, refilled in thirds on position notifications (2 s of slack).

Console, build 13, Player vs CPU through character select, loading, intro and a fight: 0 late, ~44100 frames/s,
0 clipped; limiter working in character select (peak 1.4-1.6) and in the fight (peak up to 2.2 with 6 voices).
Nobody has listened to the result yet. Not verified by ear: whether the limiter's ducking of the music is acceptable.
Output latency on Switch is now roughly two 23 ms buffers.

Remote loop notes: the title screen can ignore the first A press; hbmenu/DBI d-pad presses are sometimes dropped -
detect the highlighted row from a screenshot before every confirm (done inline this session, see transcript).
The main-menu cursor moved once with no input from the bot (stick nudge or the user) - always re-read the row.
Build 13 is on the SD card (read back over MTP, sha256 identical to build/deployed/mbaacc-13.nro).

## 2026-12-20 (evening) — build 14: tag-team match crash

User report: Koha & Mech vs Neco & Mech crashed (once "the Switch", once the game).
`port_log.txt` of the second run ended with `[FATAL] dsound: too many sound buffers`; the Atmosphère crash report
of the same time is a User Break (abort). The game makes one DirectSound buffer per voice sample of every loaded
character: that match needs 517, the table held 512 (`MAX_BUFS`). Now 8192, the mixer scans only up to the highest
slot used, and a full table makes `CreateSoundBuffer`/`DuplicateSoundBuffer` return DSERR_OUTOFMEMORY with one log
line instead of aborting. The mixer report shows the count ("517 sound buffers (most so far 517)").
Checked: the same match on Linux (`mbaa64`, exit 0, screenshots show all four characters fighting) and on the
console (Player vs CPU, a full round, 16.67 ms frames, guest heap peak 266 MiB, nothing fatal in the log).
Not explained: the first crash, described as taking the whole console down. Its log was overwritten by the second
run and no crash report could be matched to it (`atmosphere/fatal_errors/` has two undated reports).

Character select grid, bottom row left to right: Koha & Mech, Hisui, Neco-Arc, Kohaku, Neco & Mech. P1's cursor
starts on Sion (row 1, column 2), P2's on Sion TATARI (row 1, column 4); down from a 7-wide row lands one column left.
Linux route for this match: `MBAA_KEYS="1500:U,1700:S,1800:U,2000:U,2300:S,2320:S,2340:S,2360:A,2300:Down,2320:Down,
2340:Down,2360:Right,2400:U,2500:U,2700:Keypad 7,2800:Keypad 7,2900:Keypad 7,3100:U,3300:U,3500:U"`.

`tools/nx_quit.py` rewritten: reads the selection bar from a screenshot before every press, knows the versus result
menu, main menu, YES/NO check, the system error dialog and HOME, and presses nothing on a screen it does not know.
Worked once end to end on the console. It mistakes the versus submenu for the main menu (same rows); from there it
stops without confirming anything.

## 2026-12-20 (late) — build.py, build 15

- `build.py` (repo root, standard library only): finds the game in the Steam libraries or takes its folder, checks
  the files and the SHA-256 of MBAA.exe, runs analyze.py/emit.py (capstone from the current Python, `tools/venv`, or
  a `build/venv` it creates), runs `make -f Makefile.switch` in the devkitpro/devkita64 container, and assembles
  `<out>/switch/mbaacc/` (or `--sd ROOT`). Re-runs copy only missing/different files and never overwrite the save
  folders on the card. Generated files that did not change keep their timestamps (no needless recompiles).
- Tested on Linux only: full run from a clean copy of the sources (`build/cleantest/`, 1.7 min, capstone
  auto-installed), packaging/validation rules with a fake game folder (13 checks). **Never run on Windows or macOS.**
  The "without Docker" route in the README (native devkitPro) is untested too.
- `Makefile.switch` had no header dependencies: after edits to `guest.h`/`gfx.h` nine objects in the working tree
  were stale (builds 8-14 shipped with them: same code size for hle_d3d9/hle_d3dx9/kernel32_file/hle_misc, the old
  `DIE` without the log flush in gheap/gdi32/kernel32_misc/user32/rt). Fixed: every runtime object depends on all
  headers. The working tree and the clean copy now give the byte-identical mbaa.nro (build 15, sha256 d506941e...).
- Build 15 has NOT been run on the console (it stopped answering on the network before the test). The SD card
  still holds build 14.
- `.gitignore` now also covers out/, *.nro, mbaa64, mbaa_rc32, sysroot64/ (binaries built from the game's code).
  `.gitattributes` forces LF so a Windows checkout still builds in the Linux container.
- `tools/nx_screen.py IP home|mainmenu`: HOME-screen check and "press A until the main menu shows".
- Leftover: `build/cleantest/` (161 MB test copy, safe to delete).

## 2026-12-21 — build 16: arcade mode

User report: arcade mode crashed almost immediately. `port_log.txt` showed two `[RECOMP TRAP]`s (call to address 0
on one thread, "bad jump table target" inside the CRT memcpy at 0x5380f0 on the render thread). Neither names the
cause: on Switch guest address 0 is mapped, so a wild pointer keeps running until something else breaks.
Reproduced on Linux (`mbaa64`: SIGSEGV; native `mbaa` under gdb: fault in memcpy called from 0x4665a0).

1. **Sound buffer size rounded down.** 0x466460 loads a voice clip: buffer size = duration x rate computed in
   floating point (469897 bytes of 16-bit mono, an odd number), `CreateSoundBuffer`, `Lock(0, size)`, two memcpys
   - without checking Lock's result. `CreateSoundBuffer` rounded the size down to whole frames, so that Lock was
   refused and the memcpy went to an uninitialised pointer. Sizes are now kept exactly as asked; the mixer plays
   whole frames only, `SetCurrentPosition` wraps a position in the partial frame, and a refused Lock is logged.
2. **DDS with partial blocks.** Arcade loads a 333x34 DXT4 image into a 512x64 texture (D3DX_FILTER_NONE). The
   padded-copy path insisted on sizes that are multiples of 4 and aborted otherwise. Now any size: blocks are copied
   as stored; the partial edge blocks are decoded, cleared outside the image and re-encoded.

Checked: arcade on Linux (`mbaa64` 9900 frames: story text, stage map, stage 1 fight, loss, win quote; native
`mbaa` 5200 frames) and on the console (story, map, stage 1 over two rounds at 16.67 ms frames, game over back to
the logos, quit). Versus regression route on `mbaa64` exits 0. Not played past stage 1; later stages, the boss
stages, continue screen and ending are untested.
Arcade route on Linux: `MBAA_KEYS="1500:U,1800:U,2000:U,2200:U,..."` (U every 200 frames skips the story).
New tools: `tools/nx_dbi.py IP start|stop` (DBI MTP responder with selection checks), `tools/nx_screen.py`.
Worth doing: on Switch `cpu_trap` ends with `_exit` from whatever thread hit it, which lets other threads run on
(the second trap in the log); and a guard page at guest address 0 would turn wild pointers into clean crash reports.

## 2026-12-23 — arcade ending: credits over the ending scene are the game's own design

Question from a console playthrough: the ending picture and dialogue play over the staff roll — is that original?
Yes. The ending is an ordinary story script run by the interpreter at 0x515990 (mode 9, same as the arcade intro
story). Sion's ending script, read from memory on Linux, starts: BGM, fade, `XH` (background picture), `XW` (text
window), `XR 56.0` (commented "スタッフロール実行", run the staff roll), and only then the dialogue lines. `XR` sets
0x7cdc1c and loads `grp\ending\staffroll.txt` (0x501240); from then on the interpreter updates and draws the roll
every frame (0x502070, 0x501cf0) next to the script's own picture and text. No wait on sound, timers or video is
involved, so the port cannot change the order. Not compared against the original running on Windows.

First full arcade run on Linux (native `mbaa`, Sion, 10 matches, ending, credits to the end, GAME OVER, logos:
37377 frames, no fatal line). Driven from outside through /proc/PID/mem: keys by rewriting the `kscript` table,
opponent health set to 0 and player 1 kept at 11400 while jabbing (a character at 0 health only goes down when
hit). Addresses in this exe: health P1 0x5bc42c, P2 0x5bcf28 (player struct 0xAFC, red health at +4); mode values
3 logos, 2 title, 0x19 main menu, 0x14 character select, 9 story script, 0xa stage map, 8 loading, 1 match,
5 win screen, 0xb game over. The recompiled builds and the console have not been run past stage 1 this way.

## 2026-12-25 — build 17: movies (opening, title background, versus background)

Report: the screen before a match shows the characters but no background and has no music; and the opening
movie should play. Same cause: the game plays three MPEG-1 files through DirectShow and `CoCreateInstance` said
"class not registered". `Movie/MBAA_OP.mpeg` (opening, 65 s, MP2 sound), `dat/dat_m_ttl.d` (title background, bare
video stream, 14 s), `dat/dat_m_vs.d` (versus background with its jingle, 10 s). All 640x480 at 30 pictures/s
(ffprobe's "60/1" is misleading; the sequence headers say 30 and 29.97).

How the game uses DirectShow (CDxDShowMovie, open at 0x469f80, probe at 0x469a40, grab at 0x46a320):
FilterGraph + SampleGrabber; `SetMediaType(RGB24)`, then RGB32 because `GetConnectedMediaType` fails before
connection; `AddFilter`; `RenderFile`; `GetConnectedMediaType` for the size; `SetBufferSamples`; IMediaControl,
IMediaSeeking, IMediaEventEx (`SetNotifyWindow(hwnd, WM_USER+2)` for the opening), IBasicVideo, IBasicAudio.
Every frame: `GetCurrentBuffer` twice (size, then data; rows bottom-up). IVideoWindow is refused on purpose.
The probe graph for the opening movie is never released by the game (one idle player stays open).

New: `runtime/hle_dshow.c` (those interfaces, vtables checked by `tools/com_vtables.py`, which now also reads the
widl-style headers), `runtime/movie.c` (player: one decode thread per open movie against a wall clock, current
picture kept as BGRX, sound through a FIFO into the DirectSound mixer via `dsound_source`), `runtime/pl_mpeg.h`
(decoder, MIT, one local change: B pictures can be dropped undecoded when the decoder is late).
Seeking: the title screen seeks to 13.5 s when its animation is skipped, so the bare video stream gets an index of
its groups of pictures at open. Colour conversion is our own (NEON on the Switch, identical arithmetic in C):
pl_mpeg's took as long as decoding. `tools/test_yuv.c` checks it; the NEON path was run under qemu-aarch64 in a
Debian container (0 differences from the C path, at most 3 levels from pl_mpeg's conversion).

Boot flow now: logos, opening movie (any button skips it), title with its animation, then the attract demo.
Scripted routes shift: versus is now `MBAA_KEYS="1200:U,1500:U,1700:S,1800:U,2000:U,2300:U,2500:U,2700:Keypad 7,
2800:Keypad 7,2900:Keypad 7,3100:U,3300:U,3500:U"` (the first U skips the opening).

Checked on Linux: untouched boot for 9000 frames on native `mbaa` (opening 1950 of 1950 pictures, title 419,
demo versus screen 283, none dropped, sound never ran dry); versus route on `mbaa64` to frame 5101, exit 0, movie
pictures in the screenshots, sound present during the versus screen in a recording; both off switches
(`MBAA_NOMOVIE=1`, `nomovie.txt` in the game folder) boot as before. `mbaa_rc32` builds. Switch build 17 builds
and contains the NEON code; it has NOT been run on the console (unplugged).
Cost on this PC (Ryzen 5300U): opening 2.5 ms decode + 1 ms conversion per picture, versus movie 1.3 + 1 ms. A
Switch core is roughly 8 times slower, so the opening is expected to need about two thirds of a core; the decode
thread runs at priority 42 on cores 0 and 2. Each movie logs its statistics when it closes ("movie: closed
after ... shown, ... dropped; decoding took ...") - that line is the thing to read after the first console run.
`tools/test_av.c` no longer links (hle_d3dx9.c needs gfx functions it does not stub); not fixed here.

## 2026-12-25 (later) — build 18: movies on the console

Build 17 on the console: decoding was fine (opening: 1949 of 1950 pictures, 9.5 ms per picture including colour
conversion, sound never dry) but every frame took 50 ms while a movie was on screen. The profiler named it:
`D3DXLoadSurfaceFromSurface` 37.7 ms a call. The game copies each movie picture from a 1024x512 X8R8G8B8 texture to
a 1024x512 render target (from 0x519c03); source format 22 and the temporary target format 21 differ, so the copy
fell through to the per-pixel float loop. Fix in `runtime/hle_d3dx9.c`: 32-bit source to a 32-bit render target
of the same size is uploaded straight from the source rows (X8 targets sample alpha as 1 anyway).

Build 18 on the console, attract loop left alone: opening 1950 pictures shown, 0 dropped (9.7 ms per picture);
title 419, 0 dropped; versus 283, 0 dropped; sound never ran dry. Frame interval during the opening 17.6-18.8 ms
on average (the upload costs 5-7 ms on frames that fetch a picture, about one frame in ten reaches 23-25 ms),
16.67 ms on the title and versus screens. No fatal or trap lines. The "sound ran dry 166 times" of build 17's versus
movie was the counter running on after the sound track had ended; it no longer counts that.

Remote control notes from this session:
- After the console has slept, sys-botbase's virtual controller takes no input (screenshots and touch still work).
  `detachController` first fixes it. `tools/nx_hbmenu.py` (called by nx_hbmenu.sh) now does that and proves that
  presses arrive (selection one tile right and back) before the R + A that starts the game tile.
- The quick-settings panel (HOME held) ignores the virtual controller; `touch 600 85` (outside the panel) closes
  it. `nx_screen.py home` does not notice the panel.
- The boot now passes through the opening movie: `nx_screen.py mainmenu` can run out of its five presses if it
  starts during the demo; press A once more or run it again.

Ending gallery idea (asked, not started): `0x4da7f0` starts a character's ending by itself - builds
`.\story\battle\{eng|jpn}\<name>_ending.txt` from the character id in 0x7b4378[slot * 0xb], loads it, sets the next
mode to 9 (0x5ca9b4). The main menu labels are plain strings ("NETWORK MODE" is unused on the console).
