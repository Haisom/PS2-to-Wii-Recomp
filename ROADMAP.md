# Development roadmap

A source translation or link does not pass a milestone that requires a running native Wii game.

Use the [plain-English glossary](GLOSSARY.md) to look up abbreviations, build stages and evidence terms.

## 0. Repository safety and collaboration — Partial

- [x] Keep user images, firmware, extracts, and generated game outputs outside the repository.
- [x] Include project license, contribution rules, third-party notices, and ignore rules.
- [x] User created the public GitHub remote.
- [x] Open the software project to experimental contributions before playable conversion.
- [x] Explain the project’s development process, contributor options and terminology in a [glossary](GLOSSARY.md).
- [x] Verify a clean public clone, run synthetic checks and rebuild the Wii diagnostic runtime using private generated inputs.
- [x] Automate public Python, C++20 and converter catalog checks for main-branch pushes and pull requests. [First hosted run](https://github.com/Haisom/PS2-to-Wii-Recomp/actions/runs/50173362683) passed.
- [ ] Document a complete reproducible contributor build from a fresh checkout.

## 1. Disc and executable intake — Partial

- [x] Inspect selected raw-sector ISO-9660 images and resolve SYSTEM.CNF BOOT/BOOT2.
- [x] Validate supported 32-bit little-endian PS2 ELF files.
- [x] Inventory and extract common ELF, XFF, and IRX candidates with hashes.
- [ ] Cover proprietary, embedded, encrypted, and dynamically generated loaders.
- [ ] Verify intake across multiple independent input sets.

## 2. Native code translation — Partial

- [x] Generate EE C++ for the initial authorized source ELF and three XFF candidates.
- [x] Link seven Wii PPC overlay chunks containing 153 EE unit entries.
- [x] Compile 44,373 IOP entries from 11 linked IRXs and check the instruction table against historical captures.
- [x] Detect changed/uncompiled IOP code at runtime and capture a valid snapshot at 0x000256A0.
- [x] Observe calls into several statically linked EE PPC AOT entries in a Wii-target run.
- [x] Trace a loaded generated EE PPC unit returning through the native overlay loader.
- [x] Check EE translation at 4, 8 and 16 KiB and verify generated direct calls and entry tables.
- [x] Build and run the 4 KiB translation on the same Wii target and record memory traffic.
- [ ] Check the cause of differences in disc and dispatch counters across EE translation sizes.
- [ ] Cover dynamic EE, IOP, and VU code and report unsupported paths.
- [ ] Compare translated behavior against repeatable instruction-level traces.

## 3. Wii runtime and loading — Partial

- [x] Build a diagnostic Wii PowerPC DOL with STRICT_AOT=1.
- [x] Build a strict diagnostic from the ISO in one command in a fresh output directory, then run that specific executable and verify a native overlay return.
- [x] Run the DOL as a Wii target; runner trace reached boot_complete.
- [x] Make native translation mandatory in the Wii Makefile and verify rejection of STRICT_AOT=0.
- [x] Verify one generated PPC unit with a synthetic fixture; it does not verify game code or gameplay.
- [x] Replace unsupported libogc pthread-specific storage with a 32-slot LWP-handle ThreadLocal path; repeated thread lifetimes remain unverified.
- [x] Trace the sustained semaphore wait and correct the destination of asynchronous FILEIO completions.
- [x] Verify a display request and a 640×448 source copy to the Wii framebuffer.
- [x] Trace scheduler activity and distinguish draw targets from displayed pages during the solid-color frames.
- [x] Count code reloads, disc reads and scheduled threads at fixed guest vertical blank intervals. Reject comparisons when dispatch totals or disc activity differ.
- [x] Trace main thread sleep and wake requests and measure system call activity during uniform frames.
- [x] Separate semaphore traffic from blocking and correlate a sleeping worker with a candidate XFF2 call site using a second thread entry.
- [x] Verify the inferred module location at runtime and trace the worker's outstanding requests around the last resource reads.
- [x] Verify native graphics completion delivery and resumption of stage loading.
- [x] Identify the graphics completion wait after disc reads stop. Correct byte order in the Wii transfer path.
- [x] Identify the first nonuniform picture. Run 37 captured only three nonblack pixels during startup.
- [x] Identify the first recognizable interface in a private Wii-target capture. Run 39 showed a memory-card prompt with scrambled letters.
- [x] Verify readable prompt text in the Wii runner’s source image after correcting GS memory byte order in run 40.
- [x] Distinguish scheduled button presses from pad output during a private run. Both presses in run 41 occurred with the primary device disconnected.
- [ ] Identify when the Remote disconnects and verify a nonzero mapped button with the primary device connected.
- [ ] Verify a change of selection and an input-driven transition using the controller bridge.
- [ ] Verify a representative gameplay loop.
- [x] Verify a generated code overlay returned on the Wii target.
- [x] Test eight independently reusable code banks inside the 17 MiB reservation, collecting traces of nested loads and bank reuse.
- [x] Use a matching earlier trace to guide placement of blocks missed by static call analysis.
- [x] Collect reuse across hits and restored callers. Check the linked extent of every block in a ten-bank layout and verify every entry offset before staging.
- [x] Check cached native unit lookup across modules and colliding indices. Exercise it in a 43-bank Wii-target run.
- [x] Verify the effect of profile-guided placement on 4 KiB native code loads at 11 matching checkpoints.
- [x] Reuse measured sizes from a prior link. Check all 606 extents and verify a single load per observed block over the tested interval.
- [ ] Measure actual reloads for the 45-bank layout at matching guest checkpoints.
- [ ] Exercise inter-chunk calls and verify suspended callers resume after restoring their chunk.
- [ ] Verify IOP module placement/order against live loading.
- [ ] Complete kernel, DMA, timers, interrupts, memory-card, disc, SIF, and related services.
- [ ] Complete Wii-native graphics, audio, storage, and timing paths.

## 4. Wii devices — Prototype only

- [x] Compile per-title controller profiles, bind them to the boot argument and test mapping with synthetic readings.
- [x] Check Nunchuk and Classic Controller button separation against installed Wii headers at compile time.
- [ ] Verify Wii Remote, Nunchuk, Classic Controller, and GameCube profiles in converted gameplay.
- [ ] Verify IR aiming, including the requested IR Buster behavior.
- [ ] Verify MotionPlus gyro input and per-title mapping.
- [ ] Verify Zapper-style trigger controls.
- [ ] Verify Balance Board support where applicable.
- [ ] Keep traditional controls where practical and record each tested mapping.

## 5. First end-to-end native conversion — Not achieved

- [ ] Build a complete Wii PPC executable from an authorized user-supplied PS2 input.
- [ ] Show all executed PS2 paths are translated native PPC with no interpreter/emulator fallback.
- [ ] Run a representative gameplay loop as a Wii title.
- [ ] Check core graphics, audio, saves, input, and stability.
- [x] Keep a local [per-title compatibility report](COMPATIBILITY.md) with build hashes and observed limits.
- [ ] Document a reproducible gameplay check with the exact input profile and limitations.

## 6. Performance and graphics — Not started

- [ ] Measure a baseline for each end-to-end supported title.
- [ ] Measure draw time, blending, framebuffer copies and readbacks on representative scenes. Compare repeated passes with candidate Wii GX implementations and check both image fidelity and frame times.
- [ ] Profile the Wii build for feasible frame pacing or graphics improvements.
- [ ] Measure each change and record compatibility effects.

The PS2 graphics chip’s quoted 48 GB/s combines framebuffer and texture traffic inside the chip. [Sony’s breakdown](https://lukasz.dk/files/PS2Optimisations.pdf#page=22) separates those paths. The [Wii memory map](https://wiibrew.org/wiki/Memory_map) distinguishes the embedded framebuffer from main memory. Dividing an internal graphics peak by a main-memory rate cannot predict the cost of a scene. The current software rasterizer also spends CPU time on individual pixels.

## 7. Converter localization — Main CLI available

- [x] Extract main CLI help, progress and status messages independently of game data.
- [x] Build and validate a provider-neutral JSON catalog, including named formatting fields.
- [x] Document optional flat JSON exchange with community translation services.
- [x] Test English fallback and new catalogs between CLI invocations. Running commands retain their current messages.
- [ ] Expand coverage to detailed errors and helper utilities. Verify a real community service round trip.

## 8. Broader compatibility — Long-term goal

- [ ] Expand the shared core across varied executable and module layouts.
- [ ] Add optional title adapters only where formats or behavior require them.
- [ ] Publish a compatibility matrix only from repeatable end-to-end results.

## Current blockers

See [the latest trace](COMPATIBILITY.md#reproduction-history) and [next actions](AI_CONTEXT.md#resume-here). The first native overlay return is verified. No gameplay loop or control mapping has been demonstrated.

## Comparative research

### Optional REA research and contributions

- [x] Review [Reverse Engineer Anything](https://github.com/morluto/rea) for local PS2 and Wii analysis. Keep the converter independent of REA.
- [ ] Recheck [PS2 Emotion Engine support](https://github.com/morluto/rea/issues/6746) and [the proposed Ghidra profile](https://github.com/morluto/rea/pull/5240). Verify the R5900 processor selection, ELF flags and delay slots on synthetic inputs before relying on the results.
- [ ] Check [Windows Ghidra support](https://github.com/morluto/rea/blob/main/docs/providers/windows-ghidra-p0.md) and [Wii DOL import limits](https://github.com/morluto/rea/blob/main/docs/ghidra-dol.md) again when those features change. Test resident MEM1 code separately from dynamically loaded MEM2 banks. A DOL alone lacks those bank contents.
- [ ] After the first recognizable picture, check existing tests and coordinate with maintainers on an uncovered case. Favor small synthetic R5900 or Wii address-range fixtures with explicit expected results. Keep game binaries, symbols, captures and generated code private.

### Paired releases

A future paired study can compare asset inventories, equivalent scenes and controller behavior in authorized releases on both platforms. Keep the source copies and extracts external. A commercial port does not establish a general mapping between PS2 and Wii instructions.
