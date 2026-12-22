# Hardening pass: fix report

Branch `claude/hardening-pass`, based on `0e5d6a8`. There are eight commits, one or two for each phase. None has been pushed.

| Commit | Phase | Findings |
|---|---|---|
| `949db4e` | 1 | B01 B02 B03 B04 B12 B14 |
| `0235b90` | 2 | P01 B05 B06 B07 B08 P06 |
| `31f5e15` | 3 | B10 P02 P03 B09 |
| `ec03556` | 4a | A01 |
| `e486d8f` | 4b | A04 |
| `71b7693` | 5 | B11 A03 A02 P08 |
| `40f77ef` | 6a | P07 B13 |
| `37f3e4d` | 6b | P04 P05 |

The commit that holds this report also holds one cosmetic shell fix: an unused loop variable in `play.sh` is renamed to `_`.

The gamefix upstream is DrummingBird1/gow-psp-recomp at `0eef2075`.

Where the tests ran:
- Debian trixie x86_64 containers under Docker Desktop on Windows, 24 CPUs. Tests run as uid 1000 through setpriv.
- The arm64 cross-compiler container `bifrost-arm64-build`.

On 2026-12-22 the nine handheld findings were then run on the R36S at .218 (2 GB, kernel 4.4.189, Mali-G31 r13p0, KMS), from separate test copies: see "Handheld results". Every result below comes from a command that was actually run. Where something could not be run here, it says so.

## Findings

Severities are as given in the handoff: 2 Critical, 15 High, 8 Medium, 1 Low.

| ID | Original Severity | Status | Files Changed | Solution | Tests Executed | Result | Remaining Risk |
|---|---|---|---|---|---|---|---|
| B01 | Critical | Fixed and verified | port/setup/game.sh, port/launcher/play.sh | Removed the recursive delete of the old root. A file is removed only once its copy is verified. The old package's files are removed only when they add up to its VERSION. `controls.txt` is moved too. Unknown files are kept | test-migration.sh (84 checks, GNU and BusyBox), with disposable fixtures | 84/84 twice | A firmware whose tools differ from both GNU and BusyBox |
| B02 | High | Fixed and verified | port/setup/game.sh | Moves on the same card are renames. Across cards, a file is copied to a staging file beside its destination, compared, fsynced and published without overwriting, and only then removed. An interrupted move reconciles identical copies. Copies that differ are both kept and block the launch with a message on screen | test-migration.sh: cross-device mount, full disk (small tmpfs), interrupted moves | 84/84 twice | Real SD-card fsync behaviour on the handheld |
| B03 | High | Fixed and verified | port/launcher/play.sh | A per-install lock is taken first. The old install is moved before any folder or settings.txt is created. Failures of mkdir, copy and move stop the launch. Stopping setup waits for its whole process group | test-migration.sh, test-setup.sh | Pass | None known |
| B04 | High | Fixed and verified | port/setup/game.sh | A root or directory that is a symlink is refused. Links are never followed, and dangling links are kept. Hidden names, spaces and newlines are handled (dotglob, nullglob) | test-migration.sh: links, hidden names, names with newlines | Pass | None known |
| B12 | High | Fixed and verified | port/setup/setup.sh, port/launcher/play.sh | `build/version` is withdrawn first. Every marker and move is checked. `image.bin` and the 51 objects are validated before cached markers are trusted. The version is published last | test-setup.sh (42 checks, GNU and BusyBox) | 42/42 twice | None known |
| B14 | Medium | Fixed and verified | port/package.sh | The target is normalised once (`target=${1:-coo}`) and used for the case and for every cover and screenshot path | test-setup.sh package-target cases | Pass | None known: package.sh ran end to end for both games |
| P01 | Critical | Fixed and verified | tools/hdpack/hdpack.c, tools/hdpack/texpack.h | A memory budget with reservations. PNG and DDS headers are checked before a file is read whole. Arithmetic is checked. A tracked allocator is used for stb_image. Fewer pictures are converted at once when they are large | test-hdpack.sh (98 checks, ASan, UBSan, TSan), test_texpack (53) | Pass. With a 100 MB budget the peak is 76,724 kB, against 113,936 kB before, with identical output | The budget default on a 1 GB R36S is untested on the device |
| B05 | High | Fixed and verified | tools/hdpack/hdpack.c | A read or open failure, a short read, a cancel or a failed allocation stops the conversion and names the picture. It is no longer recorded as a permanent empty success. Pictures too large for memory are retried with more memory | test-hdpack.sh (chmod 000, real ENOSPC, cancel) | Pass | None known |
| B06 | High | Fixed and verified | tools/hdpack/hdpack.c | Updates append in place. A generation is kept in header word 3, which was 0 before, and in a v2 list bound to it. The last good pack stays usable at every crash point. v1 lists are upgraded | test-hdpack.sh crash-point and old-list cases (against the 0e5d6a8 converter) | Pass | None known |
| B07 | Medium | Fixed and verified | tools/hdpack/hdpack.c | Pictures are compared by size, mtime and ctime, so a deleted or reappearing source is detected. `--verify` reads every picture | test-hdpack.sh | Pass | A file changed with size, mtime and ctime all preserved is found only by `--verify` |
| B08 | Medium | Fixed and verified | tools/hdpack/texpack.h, hdpack.c, runtime/gles/rt_hd_load.h | One textures.ini parser, shared by the converter and the game. It checks the full hash token and the sections. A path never leads outside the pack or through a link | test_texpack (53), test-hdpack.sh, hd_load (69) | Pass | None known |
| P06 | Medium | Fixed and verified | tools/hdpack/hdpack.c | The status file is written only when the percentage changes. Notes are capped at 100, then counted | test-hdpack.sh, strace rename count (at most 102 for 80 pictures) | Pass | None known |
| B10 | High | Fixed and verified | runtime/gles/rt_hd_load.h, rt_gpu_gles.c | The drawing thread takes only slots the reader has published. The reader fills a job outside the lock. A failed read clears "asked" and is retried with backoff (60, 120, 240 … frames, 6 tries), or is given up at once for an unusable picture | hd_load (69 checks, ASan, UBSan and TSan) | 69/69, TSan reports no race | Driver timing on the device |
| P02 | High | Fixed and verified | runtime/gles/rt_hd_load.h, rt_gpu_gles.c, gl_proxy.c | Bytes read but not yet copied are bounded near 32 MB, including what gl_proxy still holds. GPU textures are bounded near 96 MB, and above 128 MB the least recently drawn go, never those of the current or last frame. The PNG header is checked before decoding (4096 max). DDS is bounded | hd_load: queue figures (at most 1,365 kB raw, 6,827 kB packed in flight; nothing-taken case stops at 32,767 kB); 4 boss-fight replays with the 145 MB pack on the R36S | Pass. On the R36S: 146 pack textures taken, 0 failed reads, 0 let go for memory, 0 waits; 26 MB of the pack mapped at frame 4842 | The 32 MB and 96 MB bounds were not reached by this pack; a pack larger than the GPU budget and the 1 GB unit are untested |
| P03 | High | Fixed and verified | runtime/gles/rt_hd_load.h, rt_gpu_gles.c | A texture is copied on the drawing thread only when mincore says its part of the `.aether` is in memory. Read-ahead stops at a quarter of RAM. `AETHER_HD_WARM=0/1` allows an A/B comparison | hd_load (mincore paths); B A A B boss-fight replays with the pack on the R36S | Pass. On the R36S, B A A B: new 33.31 / 33.38 ms, old 33.70 / 33.82 ms per frame; all 4 runs in step with the recording | The pack fitted in the read-ahead (145 MB of a quarter of 2 GB); the not-yet-resident path was not hit on the device |
| B09 | Medium | Fixed and verified | rt_gpu_gles.c / rt_hd_load.h, port/launcher/play.sh | No CoO folder is hardcoded. `AETHER_GAME_ID` (UCUS98653 or UCUS98737) comes from the launcher. The first `.aether` by name is used, and having several is logged. `AETHER_HD` is read before `BIFROST_HD`, and the launcher now sets both | hd_load, test-setup.sh launcher checks | Pass | None known |
| A01 | High | Fixed and verified | port/abi-check.sh, docker/abi-ref/get.sh, port/package.sh | Checks each ELF's interpreter, DT_NEEDED entries and every symbol-version need against the shipped libraries (either SDL), a Debian 10 arm64 reference (glibc 2.28, libstdc++ GCC 8) or a firmware library. readelf errors fail the check. This replaces the objdump loop that pipefail let pass silently. The check uses only readelf in the build container, so the handheld needs no binutils | test-abi.sh (15); a simulated package gate on real arm64 builds of the whole runtime, setup-ui, hdpack and both SDL builds; package.sh end to end in an arm64 container for both games | 15/15. Gate "ABI: all checked", rc 0 for both SDL builds. The newest glibc needed is 2.27 (game, SDL) and 2.17 (setup-ui, hdpack). Both packages: "ABI: all checked" for the game, setup-ui, hdpack, both SDL builds and the tools closure | None known |
| A04 | High | Fixed, hardware verification pending | runtime/gamefix/rt_gamefix.c (new), port/setup/executables.txt, translate.py, setup.sh, game.sh, play.sh, package.sh, port/gamefix-pin.sh | Before any write, the hook checks that the controller, stack frame, timeline, vtable entry, adjusted pointer and callee are aligned and inside guest user RAM (0x08800000–0x0A000000, cached or uncached view). Otherwise it stops with a runtime fault. The hook is compiled in only for a program whose decrypted EBOOT SHA-256 is listed. The digests were measured from the user's own discs with upstream's gow_disc and are deterministic. Setup re-checks the program when the disc changes. `gamefix-pin.sh` stops the package when upstream's file, address or fingerprint drift | run-gamefix.sh (24, ASan and UBSan, with the same 612 calls as upstream's file); test-gamefix-pin.sh (16); test-setup.sh disc identity; a real translate.py run on the GoS EBOOT (with and without a match, and a malformed list); first launch of both games from package.sh test copies on the R36S | 24/24, 16/16, 42/42. Translation: "known" with the hook in `f_08A65854`; "unknown" without a match; exit 1 on a malformed list. Vortex timing is 260 ms in 600 frames, as expected. On the R36S, setup.log: "UCUS98737 d22f4775… known" and "UCUS98653 2d7a3071… known", the same digests as on the PC; hook 0x08A65854 compiled in; 40 s of GoS with 0 GL errors | The Vortex scene itself was not reached on the device (no GoS recording); the hook's checks on the live game state there are tested only on the PC |
| B11 | High | Fixed and verified | runtime/gles/gl_proxy.c, gl_proxy_present.h, rt_gpu_arena.h, rt_gpu_gles.c | Only a signalled or satisfied fence frees an arena quarter. A missing fence, a failed or undefined wait, or 10 s without an answer is waited out with glFinish once. The owner then turns the arena off at its next frame. Fence failures are counted in the end statistics | run-glproxy.sh (51 checks with a stand-in GL and SDL, ASan, UBSan and TSan); 9 boss-fight replays and 2 first launches on the R36S (Mali-G31, r13p0, KMS) | 51/51 under both. On the R36S: GL thread, arena and display-list thread start every time, 0 GL errors, 0 fence failures, 0 waits for fences, every replay in step with the recording | The failure paths were exercised only with the stand-in GL: the real driver never failed. The fbdev SDL and the 5.10 kernel (g29p1) were not run |
| A03 | High | Fixed and verified | gl_proxy.c, rt_gpu_gles.c | The GL thread reports a context it cannot take to px_start, which joins it and returns 0. The restore after the shader and present threads is checked. MakeCurrent is checked at init, in the display-list thread (with a handshake) and when the drawing thread takes the context back. If even that fails, drawing stops rather than calling GL without a context. The copy program is checked before use. A px_timing race found by TSan is fixed | run-glproxy.sh (failure injection for every start step); 9 boss-fight replays and 2 first launches on the R36S (Mali-G31, r13p0, KMS) | 51/51. On the R36S: GL thread, arena and display-list thread start every time, 0 GL errors, 0 fence failures, 0 waits for fences, every replay in step with the recording | The failure paths were exercised only with the stand-in GL: the real driver never failed. The fbdev SDL and the 5.10 kernel (g29p1) were not run |
| A02 | High | Fixed and verified | gl_proxy.c, docs/building.md | `BIFROST_AFFINITY` stays opt-in. It uses sched_getaffinity's allowed CPUs, needs at least 4, takes the last allowed CPU, removes only that CPU from each thread's own mask, leaves single-CPU threads alone and gives the CPU back on failure | run-glproxy.sh (sparse masks {0,2,4,6} and {1,3,5,7}, fewer than 4 CPUs); a boss-fight replay with BIFROST_AFFINITY=1 on the R36S | Pass. On the R36S: "the GL thread has core 3 to itself (of 0,1,2,3); 12 other threads moved to 0,1,2, 0 left as they were, 0 failed", in step with the recording | One run; its speed was not A/B tested |
| P08 | Medium | Fixed and verified | runtime/gles/rt_gpu_arena.h (from rt_gpu_gles.c), rt_gpu_gles.c | When the arena fails partway, it unmaps what was mapped, deletes its buffers, VAOs and textures, clears its handles and restores the saved bindings. It is released at shutdown only when the GL thread is off | run-arena.sh (29 checks, failure at each step); 9 boss-fight replays and 2 first launches on the R36S (Mali-G31, r13p0, KMS) | 29/29. On the R36S: GL thread, arena and display-list thread start every time, 0 GL errors, 0 fence failures, 0 waits for fences, every replay in step with the recording | The failure paths were exercised only with the stand-in GL: the real driver never failed. The fbdev SDL and the 5.10 kernel (g29p1) were not run |
| P04 | Medium | Fixed and verified | rt_gpu_gles.c (flush_impl) | With hardware multitexturing, unit 0 is bound once, to the batch's first texture, instead of to s->tex first and then again. The Mali unit-1 sampler and the always-rebind rule for evicted names stay | arm64 cross-compile with no new warnings; full suite; A B B A and B A A B boss-fight replays on the R36S | Pass. Saves one glBindTexture and one glBindSampler (two recorded GL calls) per multitextured hardware batch. Not timed on the device. On the R36S, A B B A: old 31.21 / 33.94, new 32.77 / 33.87 ms per frame (the first run, on a cooler unit, is the outlier); B A A B: new 33.31 / 33.38, old 33.70 / 33.82. No slowdown; any gain is within the heat drift | The saving per frame is below what these runs can resolve |
| P05 | High | Fixed and verified | gl_proxy.spec, gen_gl_proxy.pl, gl_proxy_gen.inc (regenerated), gl_proxy.c, gl_proxy_core.h, rt_gpu_gles.c | glGenTextures from the recording thread takes names from a pool of 64, filled by one wait. Other threads and the GL thread ask GL directly. The pool is cleared with the context. The spec marks the call H (handwritten), and the generator supports H. A new program's sampler setup and 7–16 uniform lookups run in one px_call instead of one wait each. The end statistics report the pool | run-glproxy.sh (6 pool checks, plus a check that the committed files match what the generator makes); the same replays on the R36S | Pass. 103 names in 2 waits, where there were 101. Each new shader program now costs 1 wait instead of up to 16. On the R36S: 599 texture names in 10 waits (745 in 12 with the pack), 33 programs set up, 0 GL errors | The saved wait time is below what these runs can resolve |
| P07 | Low | Fixed and verified | runtime/gles/rt_stretch.c | A piece is copied with at most two memcpy calls across the ring's end, instead of one copy per frame. WSOLA, stereo and crossfade are unchanged | run-stretch.sh: 18,036,417 frames over a script with slow, paused, fast and catch-up phases, compared with 0e5d6a8 | Sample-for-sample identical, through 124 ring wraps. x86 timing, A B B A: 5.9, 5.3, 5.2, 5.9 ns per frame | Speed measured on x86 only |
| B13 | Medium | Fixed and verified | runtime/gles/rt_settings_parse.h (new), rt_host.c, port/launcher/play.sh, docs/settings.md | Lines are trimmed rather than stripped of every space. On/off and volume values are checked. An invalid value keeps the current setting and is logged; it is no longer read as off, or clamped. Over-long lines are left out on load and copied unchanged on save. `AETHER_OSD` and `AETHER_LIFT` are read before `BIFROST_*`, and both are validated. The launcher-owned values stay fixed, and the GoS lift default gives way to a player's `AETHER_LIFT` | run-settings.sh (22 checks plus 6 checks that rt_host.c matches the test's lists), test-setup.sh launcher checks; arm64 compile of rt_host.c | 22/22. Warnings are identical to 0e5d6a8's | None known |

## Build and test commands and results

All of these ran on 2026-12-23.

| Command | Result |
|---|---|
| `bash port/package.sh coo` and `gos` in `debian:trixie-slim` (arm64) | Both packaged. The ABI check passed for every binary |
| `bash tests/run-host-tests.sh` (the full suite, about 10 minutes) | `=== overall: PASS`, 494 ok lines, 0 FAIL (counts below) |
| `SRCS="…all 16 runtime units…" bash cc-rt.sh` in `bifrost-arm64-build` | Every unit rc 0. rt_gpu_gles has 2 warnings and gl_proxy 1, the same as before. rt_host's 20 warnings are identical to 0e5d6a8's |
| `aarch64-linux-gnu-gcc-14 … runtime/gamefix/rt_gamefix.c` | Builds |
| The simulated package ABI gate (`port/abi-check.sh`) | rc 0 for both the system SDL and the fbdev SDL |
| `perl gen_gl_proxy.pl gl_proxy.spec …` | Its output equals the committed `gl_proxy.h` and `gl_proxy_gen.inc` (checked inside the suite) |

Suite counts:
- test-migration: 84/84 (GNU) and 84/84 (BusyBox)
- test-setup: 42/42 twice
- test-abi: 15/15
- test-gamefix-pin: 16/16
- test-hdpack: 98/98
- arena: 29/29
- gamefix: 24/24
- glproxy: 51/51 (ASan and UBSan) and 51/51 (TSan)
- hd_load: 69/69 plus TSan
- settings: 22/22 plus 6 source checks
- stretch: identical
- texpack: 53/53

shellcheck at warning level is advisory in the runner. It reports warnings on variables the scripts get from the sourced `game.sh`, and on a few lines that predate this branch. None of them is an error.

## ABI results

| Binary | Newest glibc needed | Other needs |
|---|---|---|
| game (trial link of link.rsp) | 2.27 | CXXABI_1.3.9, GLIBCXX_3.4, GCC_3.0 |
| libSDL3.so.0 (system) | 2.27 | |
| libSDL3.so.0 (fbdev) | 2.27 | |
| setup-ui | 2.17 | |
| hdpack | 2.17 | |

All are within the glibc 2.28 floor and the Debian 10 libstdc++ and libgcc_s. The handheld needs no binutils: readelf runs only in the build container.

## Measured performance

All figures were measured in this pass, on x86 unless stated otherwise.
- **hdpack**, 6 RGBA PNGs of 2048×2048, 3 threads: 113,936 kB peak and 0.5 s before; 113,892 kB and 0.5 s after; 76,724 kB with `AETHER_HDPACK_MEMORY_MB=100`. The output is identical in all three.
- **Texture queue** (hd_load): at most 1,365 kB raw and 6,827 kB packed are read but not yet taken. The reader never waited while the drawing thread took textures.
- **Audio stretch**: 5.9, 5.3, 5.2, 5.9 ns per frame, in A B B A order.
- **GoS Vortex fix**: 260 ms of Vortex in 600 frames of 16–17 ms, matching 0.026 per ms.
- **translate.py with the identity check**: about 2 s for 20,328 functions on the real GoS EBOOT.
- **P04 and P05** were counted rather than timed:
  - 2 GL calls fewer per multitextured batch.
  - 1 wait per new shader program instead of up to 16.
  - 1 wait per 64 texture names instead of 1 per name.

  The time this saves on the R36S is not measured.

## Handheld results (R36S at .218, 2026-12-22)

The R36S was idle when the tests started. It runs kernel 4.4.189 with Mali-G31 r13p0 through KMS.
- The installed `aethercoo` and `aethergos`, their saves and their settings were not touched. Their files kept their timestamps.
- Each game was packaged by `package.sh` from this branch and installed as a test copy in `/roms/aether-test`. The test copies used copies of the ISOs, and their first launch went through their own `play.sh`.
- The replays used the recorded boss fight with the test copy's files. Both binaries were built by `build.sh` from the same generated code: 0e5d6a8 (A, sha256 `49ceb179…`) and this branch (B, sha256 `88322f3b…`).
- The runs were in rush mode, frames 4850–6239 were scored, and the GPU was capped at 400 MHz, as in every earlier test. The unit cooled below 62 °C before each run and peaked at 82–85 °C. No thermal or clock limit was changed.
- When the tests ended, `/roms/aether-test` and the scripts were removed. EmulationStation, the CPU governor and the GPU top clock were back as before.

| Check | Result |
|---|---|
| First launch, CoO | Built in 244 s. `[50 s] program: UCUS98653 2d7a3071c326142a4252a4ded41f816ff85aaa3c30d1e8a03ddd07ca2e73dc80 known`. The game ran 40 s: GL thread, display-list thread and arena on, 35 texture names from the pool in 1 wait, 0 fence failures |
| First launch, GoS | Built in 296 s. `[81 s] program: UCUS98737 d22f47753ad3db0dab8e263c2e11b6448f6b9f7a7e2a54e49b359d1d6e26792a known`. `build/executable` lists hook `0x08A65854 rt_gos_advance_controller(c)`. The game ran 40 s with 0 GL errors, 58 names in 1 wait and 0 fence failures |
| Boss fight, A B B A, no pack | a1 31.21, b1 32.77, b2 33.87, a2 33.94 ms per frame (GE 23.21 / 23.03 / 23.25 / 23.55). a1 was the first run on a cooler unit |
| Boss fight, B A A B, 145 MB pack | hb1 33.31, ha1 33.70, ha2 33.82, hb2 33.38 ms per frame (GE 23.18 / 23.76 / 23.87 / 23.18). New runs: 146 pack textures, 0 failed reads, 0 let go, 0 waits |
| Every replay (11 in all) | In step with the recording (0 frames at another game time), 0 GL errors. New runs: 0 fence failures, 0 waits for fences, 599 texture names in 10 waits (745 in 12 with the pack) |
| Core pinning, `BIFROST_AFFINITY=1` | "the GL thread has core 3 to itself (of 0,1,2,3); 12 other threads moved to 0,1,2, 0 left as they were, 0 failed". The run stayed in step |
| Memory with the pack | Peak RSS: old 290 MB, new 316–319 MB. At frame 4842 of a new run, 26 MB of it was the pack's read-only shared mapping (page cache the system can reclaim), which accounts for the difference |

Not covered on the device:
- the GoS Vortex scene;
- the fbdev SDL and the 5.10 kernel;
- the 1 GB unit;
- a pack larger than the memory bounds;
- real driver failures, which never happened.

## Hardware validation checklist

Done on 2026-12-22 (see above): 2 (both games, except moving the ISO), 4 (KMS only), 6 and 8. Still to do: 1, 3, 5 (beyond the 145 MB pack), 7 and 9, plus the fbdev and 1 GB checks.

Run these on the R36S, and on the 1 GB unit where memory matters. Check that no game is running first, and use speed A/B tests in A B B A order.

1. **Migration.** Start from an old-style install on a disposable card. All saves, settings, controls.txt and covers arrive, `move.log` is clean, and nothing is deleted from the old folder that was not copied.
2. **Setup.** Run a first install from the ISO. `setup.log` shows `program: UCUS98737 d22f47753ad3… known` for GoS and `UCUS98653 2d7a3071c326… known` for CoO. Moving the ISO keeps the build: one decrypt, no retranslation.
3. **GoS Vortex.** Play the scene where it fires. The timing feels unchanged, and `play.log` has no gamefix fault.
4. **GL thread.** `play.log` shows the GL thread started, `fence failures 0` at exit and the arena on. Check both SDL builds (KMS and fbdev).
5. **HD pack.**
   - Convert a large pack on the 1 GB unit and watch peak memory.
   - Play 30 minutes with the pack. There should be no stutter beyond the baseline and GPU textures should stay near 96 MB.
   - Do an A B B A run with `AETHER_HD_WARM=0` and `=1`.
6. **Frame time** (P04/P05). Do an A B B A run of 0e5d6a8 against this branch in a heavy fight scene. The texture-name and program waits in the end statistics should be lower.
7. **Settings.** Put an invalid `show_fps=maybe` in settings.txt. `play.log` names the line and the setting keeps its value. Menu changes still save.
8. **Affinity.** Opt in with `BIFROST_AFFINITY=1`. The log shows the CPU chosen from the allowed set.
9. **Audio.** With stretch on, audio during slowdowns and fast-forward sounds as before.

## Compatibility and rollback

- **Formats.** The `.aether` pack format is unchanged. The generation goes into header word 3, which was 0, and the runtime ignores it. Version-1 lists are read and upgraded. Saves, settings.txt, controls.txt and texture packs are read as before. The only difference is that an invalid settings value is now ignored and logged instead of being taken.
- **Environment.** `BIFROST_*` variables still work. Each `AETHER_*` variable is read first where one exists (HD, OSD, LIFT, GAME_ID). The launcher-owned values (settings file, HD path, thread switches) stay fixed by `play.sh`.
- **Games.** The hook is in only for the two measured programs. Any other EBOOT, such as a hacked or other-region one, gets the translated function and runs without the Vortex fix. The two titles UCUS98653 and UCUS98737 stay supported. No release version was changed. `executables.txt` is part of CODE_VERSION, so builds are refreshed once.
- **Undo switches.** Without rebuilding:
  - `BIFROST_NO_ARENA=1` turns the arena off.
  - `AETHER_HD_WARM=1` brings back read-ahead.
  - `BIFROST_AFFINITY` is off by default.
  - `BIFROST_ALL_UNITS` and `BIFROST_UBERSHADER` are unchanged.
- **Rollback.** Each phase is its own commit and can be reverted on its own. Phases 5 and 6b both touch `gl_proxy.c` and `rt_gpu_gles.c`, so revert 6b before 5. After a revert of 6b, regenerate the proxy with `perl gen_gl_proxy.pl`; the reverted files already match.
- **Upstream drift.** `port/gamefix-pin.sh` makes `package.sh` stop if upstream's `rt_gamefix.c` (LF sha256 `58d073c6…`), the hook address or FUN_00261854's fingerprint change. The copy then has to be reviewed again.
- **Not done here.**
  - No push.
  - Only the handheld runs listed in "Handheld results".
  - `package.sh` now runs end to end in an arm64 container: it ran for both games on 2026-12-22.
  - The vulkan-renderer branch, the main checkout and `release-v1.1` were not touched.
