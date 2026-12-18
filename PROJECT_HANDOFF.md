# Project handoff

Use [AI_CONTEXT.md](AI_CONTEXT.md) for the current blocker and [COMPATIBILITY.md](COMPATIBILITY.md) for tested results. [ROADMAP.md](ROADMAP.md) tracks the remaining work. Native code execution has been observed in both resident code and a loaded overlay. A playable title remains unverified.

Contributors can work on the [experimental converter](https://github.com/Haisom/PS2-to-Wii-Recomp) at any development stage. Keep game data and all generated code, binaries, cards and traces outside Git. Share reproducible methods and measured results only.

## Reproduce a diagnostic build

Use the repository root and a fresh private directory for all outputs. The commands below assume a working host C++20 compiler and CMake, Python 3.10+, devkitPPC and libogc. Set DEVKITPRO, DEVKITPPC and PATH for the chosen installation. Use forward slashes and paths without spaces for Make variables. This example uses a single-configuration CMake generator. Adapt the host executable location for other generators.

For a fresh Windows build, the [combined command](README.md#building-a-native-diagnostic-on-windows) automates the stages below after building eerecomp. To run them individually, first follow the intake and IRX steps in the README, then generate the resident EE units and overlay plan from the matching disc.

~~~powershell
$work = 'D:/work'
$rt = './third_party/ps2-native-recomp/runtime'
cmake -S tools/eerecomp -B "$work/host" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/host"
python ps2wii.py scaffold D:/authorized-input/disc.iso --output "$work/title"
python ps2wii.py translate-game "$work/title/assets/game.elf" --recompiler "$work/host/eerecomp.exe" --modules "$work/runtime-inputs/runtime-candidates" --output "$work/ee"
python ps2wii.py compile-ppc "$work/ee/generated" --runtime-include "$rt/include" --compiler "$env:DEVKITPPC/bin/powerpc-eabi-g++.exe" --optimization Os --jobs 4 --output "$work/ee-objects"
python ps2wii.py plan-overlays "$work/ee/generated" "$work/ee-objects" --slot-bytes 2097152 --output "$work/plan"
$env:PS2WII_GENERATED = "$work/ee/generated"
$env:PS2WII_GAME_OBJECTS = "$work/ee-objects"
$env:PS2WII_OVERLAY_PLAN = "$work/plan"
$env:PS2WII_IOP_GENERATED = "$work/iop-generated"
$env:PS2WII_BUILD_ROOT = "$work/wii-build"
$env:CXX = 'powerpc-eabi-g++'
& "$env:DEVKITPRO/msys2/usr/bin/make.exe" -j4 -f wii-runner/Makefile STRICT_AOT=1 CODE_OVERLAYS=1 BOOT_DIAGNOSTICS=1
~~~

Check each exit code. The combined command has completed a fresh build from the ISO in this workspace. A separate clean checkout still needs verification. Changing a shared header or compiler configuration may require regenerating inputs. Never combine objects or traces from different source revisions without checking provenance. The experimental `--units-per-chunk 1` option can be passed to `build-diagnostic` or `plan-overlays` to put each generated unit in a separate code block. It changes the plan and requires new profiles.

Run the [isolated probe](README.md#testing-a-generated-wii-diagnostic) and export a new report before restaging. Missing IOP paths may be supplied as additional PS2WIOP1 inputs after the linker directory and before a fresh output path. Keep the linked folder in the list for module placement. A new code variant requires a new native build. If a VU program is encountered, generate its strict native table and set PS2WII_VU_GENERATED. Never skip an unsupported path to force progress.

The 2 MiB planning limit is an experiment for this input. The default plan uses eight equal banks inside the existing 17 MiB reservation. When earlier traces show unresolved conflicts, the planner tries unequal sizes and keeps the lower conflict score. Each unequal bank accommodates its largest assigned block plus 32 KiB of estimated linker overhead, rounded up to 4 KiB. Actual linked extents including BSS must fit. See `bank_sizes` in the package's build-report.json for the selected layout. A single unit larger than the planning limit requires a larger limit and a new plan. The earlier single-bank plan used 16777216. Compare otherwise matching builds before making a performance claim.

The version 2 index appends a big-endian 32-bit bank offset to each 176-byte chunk record. Entry offsets stay relative to the start of their own block. The loader still reads version 1 as a single bank at offset zero. It invalidates overlapping blocks before writing, checks the CRC and synchronizes the caches before dispatch. It restores a suspended caller before returning, even if an earlier nested call evicted that code.

For repeatable placement experiments, run the first build without profiles. Save each probe with `inspect --summary --output` and a fresh output directory. To use sampling data from prior runs of the same title and plan, set the variable below before repeating the Make command and staging the resulting package.

~~~powershell
$env:PS2WII_OVERLAY_PROFILES = "$work/run-01/observations.json $work/run-02/observations.json"
~~~

Use one or more space-separated paths without embedded spaces. Remove the variable for a fresh unprofiled build. The layout check matches ordered chunk membership. It cannot establish that two discs have identical content. Use the recorded disc and boot hashes for that check. Load indices are sampled and the retained trace is a ring, so a missing marker is inconclusive. Compare the staged index hashes as well as the DOL hashes because a relink can change bank placement without modifying the DOL.

For private VU captures, build tools/vurecomp with CMake. Run the resulting vurecomp executable with the exported vu1-recordings folder or a dash, a new output folder, optional --vu0-dir followed by the vu0-recordings folder, and --strict-aot. Supply the output folder to Make, never the raw recording folder. Code generation alone is insufficient to verify execution.

Diagnostic builds also report completed block reads and references that switch blocks. A return to the caller counts as a reference. For the first 256 distinct blocks, each reuse adds one to the weight of each distinct intervening block. Earlier builds tracked 64 or 128. The trace flags truncation if more blocks are seen. These weights reveal potential conflicts even on hits. The planner combines them with sampled evictions, then tries cheaper placements. Reported weights do not predict the exact number of loads. These counters are sampled while the game thread runs.

## Reproducing profile-guided grouping

The default EE translation spans 16 KiB per unit. With a newly built host tool, pass `--ee-unit-kib 4` or `--ee-unit-kib 8` to `translate-game` to try finer splits before recompiling the objects. The command checks each resident and relocatable unit's address, source file, entry table and switch cases. It also checks directly emitted calls against the destination unit and entry. See `ee_dispatch` in `translation.json`. Indirect calls and runtime behavior still require native tests. Distinct unit widths require their own source, object, plan, profile and build directories.

Start with a single-unit plan from `plan-overlays --units-per-chunk 1`. Link, stage and run that plan using the commands above. Save the matching observations as `$work/single/observations.json`. Use the same sources and object files to make a fresh grouped plan.

~~~powershell
python ps2wii.py plan-overlays "$work/ee/generated" "$work/ee-objects" --slot-bytes 2097152 --group-profile "$work/single/observations.json" --min-reuses 10000 --output "$work/grouped"
if ($LASTEXITCODE) { throw "Grouping failed" }
$env:PS2WII_OVERLAY_PLAN = "$work/grouped"
$env:PS2WII_OVERLAY_PROFILES = "$work/grouped/placement-hint.json"
$env:PS2WII_BUILD_ROOT = "$work/grouped-build"
& "$env:DEVKITPRO/msys2/usr/bin/make.exe" -j3 -f wii-runner/Makefile STRICT_AOT=1 CODE_OVERLAYS=1 BOOT_DIAGNOSTICS=1
~~~

The placement hint projects single-unit measurements onto the new groups. Gather a new trace to measure actual behavior. `inspect` selects the latest complete checkpoint across the two alternating trace files. Keep all profiles and game-derived outputs outside Git.

To try a new placement without changing the grouping, keep the original plan and set `PS2WII_OVERLAY_PROFILES` to the matching `observations.json`. Rebuild in a separate output directory. The export includes `overlay_memory_bytes` in index order, including zero-fill space. Older profiles omit this field and use the original 32 KiB allowance per block. For matching measurements the planner also tries the larger of the estimated and observed sizes plus 1 KiB, rounded up to 256 bytes. It accepts this alternative only if it improves the conflict score without increasing the size-weighted penalty. The linker checks every new extent before publishing the index. If a new link outgrows a bank, collect a fresh profile from an unprofiled build.

## Reading a diagnostic trace

With `BOOT_DIAGNOSTICS=1`, the private observation file includes the following data from the retained checkpoint.

- `execution_windows` pairs a sample taken every 131,071 outer EE dispatch returns with counts of thread switches, semaphore waits, blocks, signals, wakes and polls. Each pair must have the same dispatch count. The sample identifies the next PC, module offset, return address, active thread, return reason and next scheduled event in guest cycles. A resident address uses base zero. A module that cannot be confirmed is labeled unknown. The last blocking and waking calls need not refer to the same event.
- `draw_samples` records the draw count and textured draw count since the previous source copy. It samples two consecutive copies out of 16 and changes in draw count. The last draw and active display use 8 KiB page numbers and GS pixel formats. A matching page does not establish that a draw changed visible pixels.
- `activity_samples` records cumulative successful overlay loads and bytes, disc transfer counts, received bytes, short reads and last offset every 16 guest vertical blanks. Disc counters track calls reaching the reader through the sector and byte read paths after indexing. The associated EE thread entries count switches into each ID during the interval. Each record includes the current or saved PC and any wait object. The main thread and current thread are included even if never switched in. Discarded trace lines may leave a partial list.
- Inspect `source_picture` and the private bitmap before claiming a recognizable image. A single color or a changing PC cannot establish a successful conversion. Earlier checkpoints may have rolled out of the retained trace.

Run `python -m tools.wii_probe compare-loads BEFORE AFTER` on two private export directories. Use the same game, boot configuration, Wii DOL and chunk membership with different linked overlay indices. The command checks trace hashes and compares only retained frames with matching dispatch counts and disc activity and no short reads. If none match, check the counters at the last shared vertical blank. Matching these counters cannot establish identical game state or a frame rate.

Diagnostics retain the first 32 activity counters as they leave the 256-event ring. This preserves early comparison points when the tests end at different times. Older counters can have no thread details because only the recent events retain thread records.

For a longer diagnostic after collecting a placement profile, pass `PS2WII_REUSE_PROFILE=0` to Make. This skips the pair counters and the large per-checkpoint profile output. Existing profiles still guide linking. The resulting trace retains cumulative load totals in `activity_samples` and marks `overlay_profile_disabled`. It cannot supply a new placement profile. The default remains `1`.

Recent thread samples include entry and return addresses, pending wakes and the count and last caller of system calls since the preceding sample. System calls from handlers can count toward the interrupted thread. `sleep_events` keeps the latest attempt for each sampled target and operation, with its original frame, guest cycle, caller, return address, handler address when present, outcome and pending wake count. The same event can appear in multiple snapshots. A blocked sleep records the provisional return value before rescheduling. Use the action and thread state to determine whether the thread resumed.

Every 16 guest vertical blanks, `semaphores` lists valid semaphore IDs with activity or queued waiters, including the last callers of WaitSema and SignalSema. The per-ID counters cover the interval and can span ID reuse. The thread list also includes workers which never became runnable. Every 32 vertical blanks, `services` includes private IOP thread and SIF reports. A rolling trace may contain only part of a report.

### Checking a menu with diagnostic inputs

First capture the screen without any test inputs. Confirm its timing and available actions. Use a disposable card with no personal saves. To reproduce a press, add one or more `--press VBLANK BUTTON DURATION` options to `wii_probe stage`. A synthetic example is `--press 258 down 3 --press 262 cross 1`. The first pulse is active at guest vertical blanks 258 through 260. Vertical blank 261 leaves the synthetic buttons released. Copy numbers can lag these counters.

The host accepts up to eight ordered pulses starting at 1 through 999999, lasting 1 through 60 vertical blanks each. Leave at least one released vertical blank between pulses. The [button names](wii-input/README.md#per-title-controls) refer to normalized inputs before the selected profile remaps them. The strict diagnostic checks the boot argument in the private `BUTTONS.BIN` request. Restage without `--press` to remove it.

Pulses add to the primary controller’s current readings. They do not connect a missing controller, simulate a sensor, change the mapping or write to game state directly. Avoid other input during the test. The Wii can miss a short pulse if it does not poll during the interval. Examine `button_pulses` for observed presses and releases, connection state and the pad mask sent. An empty event list can mean the run ended early. Check captures before and after each event. Only a separate hardware test can verify a physical controller.

### Graphics completion and private pictures

To reproduce the run 40 capture, use the strict 4 KiB layout with 606 separate native blocks, 209 banks and reuse collection disabled. Stage with `--picture-interval 18 --ee-frames 304`. Allow the diagnostic to reach at least 311 copies. In the export inspect the prompt and its selection marker visually. The observed 1,050-second time limit is specific to one machine and workload. Keep the captures private.

The `finish_samples` entries record cumulative GS FINISH register writes at the given framebuffer copy. They are independent of the game's interrupt callback and any visible change. Use a private snapshot to check the callback's state when investigating a wait.

The default capture is the first source image with any RGB variation. Even a few pixels qualify. To inspect a fade, add `--picture-interval 6` to `wii_probe stage`. The runner preserves `first.bmp` and saves up to 16 more nonuniform pictures separated by at least six framebuffer copies. The interval can range from 1 to 255. In the private export, the number in `frNNNNNN.bmp` is the copy number. Inspect `followup_pictures` for dimensions and digests. Review the images visually before claiming a recognizable screen. Keep every capture outside Git.

### Private EE snapshots

To compare work queues before and after a transition, append `--ee-frames 176 192 208 272` to the `wii_probe stage` command. Choose up to four distinct positive guest vertical blanks divisible by 16 and below one million. Run the generated Wii executable, close Dolphin and use `inspect --summary --output` as usual. Snapshots are disabled by default. Allow 33 MiB each, plus free space for the other recordings. Writing to the test card can alter host timing. Avoid using these runs as performance benchmarks.

The export contains a private `eeNNNNNN.bin` per completed request. Check `ee_snapshots`, `missing_snapshots` and `snapshot_errors` in `observations.json`. Each complete file begins with `EES1`, followed by the frame, thread count and memory length as big-endian 32-bit words. Each thread has 40 big-endian words giving ID, entry, PC, status, wait type, wait object, entry module base, return module base and the low 32 bits of the 32 general registers. The 32 MiB EE memory section begins at `ram_offset` and uses guest byte order. Verify the recorded SHA-256 before reading it. These files may contain game code, assets and saves. Keep them outside Git. They are insufficient to restore execution.

For a private, symbol-bearing XFF2 module from the same build, use the optional offline helper. Supply the target thread and the exact name of a suspected direct call from your local analysis. Omit `--vblank` to use the last retained sample.

```text
python -m tools.xff_trace <observations.json> <module.xff> --thread <id> --callee <symbol> --vblank <sample>
```

The helper matches a named JAL relocation eight bytes before the return address and requires a different thread entry to land on a named function at the same candidate base. It shows every match. The preceding 128 bytes of static calls may include unrelated code. Check the observed module base and actual control flow before changing behavior. Indirect calls, stripped symbols and an incomplete thread list can leave no match. Keep all output private.

When the requested vertical blank has a snapshot, the helper uses the saved registers even if detailed thread activity has expired from the trace. The fields `entry_base_matches` and `ra_base_matches` compare the hypothesis with the dispatcher’s observed module bases. A zero base means resident code or an unresolved address and produces a null result. Neither confirms the match.

REA remains optional. Its [Windows Ghidra integration](https://github.com/morluto/rea/blob/main/docs/providers/windows-ghidra-p0.md) excludes ELF and DOL imports. Its [DOL analysis](https://github.com/morluto/rea/blob/main/docs/ghidra-dol.md) on supported hosts covers the resident MEM1 image and excludes the separate MEM2 code banks. Recheck the [proposed R5900 profile](https://github.com/morluto/rea/pull/5240) before trying it on an EE executable. The converter does not depend on REA.

The loader resolves each unit's module-local block number to a validated table slot during initialization. Its lookup cache stores immutable unit metadata. It always checks bank residency before calling native code. When choosing unequal banks, the planner also tries ordering conflicts by the estimated cost of reloading both blocks per byte of reserved memory. This alternative must reduce the conflict count without increasing the size-weighted penalty. Both scores are estimates. Compare real reads at matched guest checkpoints before claiming a performance change.

## Synthetic verification

`python -m tools.check --cxx clang++` runs all public checks and prints a short summary. Use `g++` to match the [GitHub Actions workflow](.github/workflows/synthetic.yml). Set the temporary directory outside the checkout. The hosted job has no game inputs and cannot verify a native title run.

Run synthetic checks with `python -m unittest discover -s tests -v`. Compile `tests/overlay_profile.cpp` with a C++20 host compiler and `-I wii-runner/include` to a private scratch directory. Its six references should yield four reads and pair counts of 1, 2 and 2. No disc is needed.

Compile and run `tests/overlay_lookup.cpp` the same way with assertions enabled. It checks duplicate entries, colliding indices, missing units and reuse of a unit number in another module.

Use the same command with `tests/activity.cpp` to check partial reads, zero-length requests and cumulative byte counts beyond 4 GiB.

`tests/trace_history.cpp` exercises chronological order, checkpoint retention, line length and repeated wraparound with a small ring.

Compile `tests/controls.cpp` with `-I wii-input/include`. Its synthetic calibration packet matches `tests/test_input_profile.py`. The [input guide](wii-input/README.md) covers profile settings and limits. Compare runs with matching controller profile hashes.
