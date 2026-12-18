# Compatibility evidence

## Shadow of the Colossus, US release (SCUS-97472)

**Experimental native diagnostic only.** Tests began on 2026-12-16 from an authorized local ISO. The reference system was Dolphin running the generated Wii DOL, with a private FAT32 image, original disc copy, generated PPC code and isolated settings. No retail hardware test has been performed. See the [glossary](GLOSSARY.md#reports) for diagnostic terms.

| Stage | Evidence |
| --- | --- |
| Disc and executable | Boot ELF identified through SYSTEM.CNF. The staged disc passed SHA-256 readback. The tool checks the DOL and overlay files on restaging. |
| IOP translation | Linked 11 IRXs. Static scans from 24 earlier captures yielded 6,570 distinct address and instruction pairs, all present in the new 44,373-entry native table. This check cannot cover future paths. |
| Resident EE execution | The runner initialized and dispatched to static PPC code at guest PC 0x00100010. |
| Loaded native code | The overlay loader checked file size and CRC, loaded executable PPC code and recorded a return from unit 2, entry 171, at Wii address 0x92320704. |
| Controls | A per-title IR profile loaded in an earlier run. Run 41 found the default Remote disconnected at both scheduled button presses. No valid IR point, menu response or gameplay mapping has been verified. |
| Stability, saves and audio | No representative gameplay, sustained stability, saving or audio verification. |
| Performance and graphics | A 512×448 source capture shows a readable memory-card prompt in run 40. No gameplay baseline. Guest timing counters do not measure rendered FPS. |

### Reproduction history

Follow the [diagnostic build](PROJECT_HANDOFF.md) and [private probe instructions](README.md#testing-a-generated-wii-diagnostic). SHA-256 values identify tested builds, which remain private.

1. A capture at IOP PC 0x00025730 exposed a missed callback. The linker now considers relocated executable addresses and module entries at offset zero. The revised build completed all six observed module requests and no longer recorded that miss in the test window.
2. An 80-second run with DOL `1187e458d5eb9e0dba831e2f4a529a135d87b21b4a7f8b1d2c8b82351ce18bbd` held at 163 dispatches. A subsequent trace located the main wait at 0x00107028, returning to 0x0010CB24. The file service notified the EE without writing the reply into EE RAM.
3. The corrected 9,202,880-byte DOL `9f32fddbc39b5eccfb55b58bf14aefcde277817e18360f3e66f46506ef9bd04f` ran for 80 seconds. The stat reply carried ID 13, reads of 26 and 415,908 bytes succeeded, and a loaded overlay returned. The last observed dispatch count was 1,215 at guest PC 0x0010B598 with zero frames presented.
4. Direct reads removed two file-sized temporary allocations. The 9,202,624-byte DOL `1d44446ce3e8af44db2487b6326e333d5b7a441c61f1d37a16d65f0de0e88ba6` ran for 100 seconds. It read 1,650,876 and 2,141,864 bytes, reached 2,442 dispatches and recorded repeated nested reloads of two roughly 16 MB blocks. Last observed guest PC 0x01254E94, timing counter 18, zero presentations.
5. A 2 MiB plan split 153 units into 46 blocks. All entry offsets and memory extents fit inside eight banks of 2,228,224 bytes each. In 110 seconds DOL `62d9e44ff0706057e75825c430018c47480971dba1778367b6079e23772b69f0` reached 3,725 dispatches at 0x012563AC. Reuse was observed, but the load counter reached at least 2,048. The first observed working set included seven distinct blocks.
6. A layout guided by that run separated the seven blocks. DOL `316b413bb9c7a93847eacc9a5a1e05005b9d83cd39a0f1f5b889240eaf8e5a32` reached 6,614 dispatches at 0x01189B08 and 67 guest vertical blanks in the next 110-second window. The trace recorded multiple evictions of block 23 by block 27 and zero presentations. Counts show different startup paths reached within the probes. They are insufficient for a frame-rate or stability claim.
7. The same DOL with two placement profiles and index SHA-256 `422f1d579a06f4759ac138e6198b40ea9d1c0e2bca38a6991cd36b186b4505d0` reached 6,571 dispatches and 66 guest vertical blanks in 110 seconds. The last sampled load number was 32. No presentation was recorded.
8. The display-enabled DOL `dce67f9867c5403acde1cd28b260ae83ce2acc7bbfd502b7d37dbc752e623e7b` with two profiles ran for 180 seconds. The first 640×448 copy occurred at guest vertical blank 4. The last sample showed 64 copies, 67 vertical blanks and 6,648 dispatches at 0x011FC65C. No nonuniform image was captured. The trace recorded at least 1,114 loads, including repeated replacements of block 24 by 36.
9. A 310-second run of the same DOL used four profiles and index `95cc1d5a739f8a2174f544e5c4bd591ed60fd243df7a8cdb2bdf77dbb36d70f3`. Despite resolving all 37 sampled conflicts, the trace showed repeated displacement of block 37 by 22 through load 1,024. The final sample recorded 6,641 dispatches at 0x011EF988, 67 vertical blanks and 64 framebuffer copies. This motivated measuring reuse across hits as well as disk reads.
10. DOL `7ddd738d6278fb15ae09d4f540e9abd973eaba42cd30c5d7304d6afedc1adcaf` added reuse counters. In 230 seconds, index `d2d274351196ee8e80a60a42fd7e446a9d8d18358906436dbc4ca600db15783c` produced 147,418 block switches, 1,465 reads, 6,606 dispatches, 67 vertical blanks and 64 copies. The loader reported restoring an evicted caller. Repeated conflicts between blocks 23 and 26 dominated the reads. A four-worker relink reproduced the index and all payload bytes.
11. With that additional profile, the same DOL ran for 230 seconds with index `e15fa2838b38b480429ec053cfffdc55b760a8342f55a5d56727bfabe7658b0a`. It recorded 204,672 block switches, 978 reads, 7,601 dispatches, 75 vertical blanks and 72 copies. Last observed guest PC 0x011FC65C. No nonuniform image or stop was captured. Host load varied, so these are trace counts only.
12. A 260-second run with index `7062c8ed112ab52befb5059ff04af98757af96130b6a9dd3b3f8497a0aba14b0` ended after the sixth module response with no retained block or frame samples under high host load. This trace provides no evidence for the new placement.
13. A 270-second repeat of that eight-bank package reached 11,211 dispatches, 95 vertical blanks and 92 framebuffer copies. It recorded 2,004 reads for 260,077 block switches. No nonuniform image was captured.
14. The same DOL with ten variable-size banks and index `f508037e5db2b41a6bdaff18bf9c72aa63e7dc29d9c546270300c777be67a43d` reached 12,665 dispatches at 0x011FC65C in 270 seconds, with 104 vertical blanks, 101 copies, 293,899 switches and 1,586 reads. Neither trace contains a stop report. These samples do not establish gameplay or a graphics improvement.

### Rebuilding from the disc

The Windows `build-diagnostic` command ran extraction, module linking, translation, compilation and packaging from the authorized ISO into a new directory. All 168 generated EE sources and headers, 89 generated IOP sources and headers and 167 EE object files matched earlier copies byte for byte. The first independently rebuilt DOL differed in five bytes in the runner's clock string. The EE compiler emitted 124 vector argument warnings and 167 vector return warnings with devkitPPC GCC 16.2.0. The runtime build emitted nine more warnings of the same ABI class. Full vector behavior across translation units remains unverified.

The 9,209,664-byte DOL `a5c4ab6eb642bca1d6c45d21803203b29faf2e58084608a8ced733e269015069` with index `acb08b9587bdd0b79abdd2b9b3b8754893390c9da931d6a0e0f9cd73eb29adff` ran for 145 seconds without placement profiles. A loaded unit returned at Wii address 0x931C303C. The last retained sample showed 3,725 dispatches at 0x012563AC, 27 guest vertical blanks and 24 framebuffer copies. It recorded 3,545 reads and no nonuniform image.

In a separate incremental build, removing the build clock from Wii diagnostics and then forcing recompilation of the affected runtime object at a different time produced DOL hash `9c63bf8730d536bb092d2197293d91b4cd71bf2d5d99648b6cca21bd7d26f4aa` both times. This checks that source of nondeterminism only.

### Smaller code blocks

The single-unit plan generated byte-identical resident wrappers and entry tables. Its 153 separately linked blocks fit 32 banks with static placement. A 200-second run of DOL `7ddd738d6278fb15ae09d4f540e9abd973eaba42cd30c5d7304d6afedc1adcaf` and index `0ba18bffa0e02d5096e4175998b47de1079000c7f4d6799db381038caef913e4` reached 6,997 dispatches, 70 vertical blanks and 67 copies. It recorded 11,607,980 block switches and 11,510 reads. The trace showed at least 81 different blocks. The reuse matrix covered only the first 64. Blocks 77, 78 and 79 were especially active. No nonuniform game image was captured.

A subsequent 190-second diagnostic left an empty trace at shutdown. No result can be inferred. The runner now alternates trace files and marks completed writes. Host tests cover interrupted writes.

The first reuse profile informed a 44-bank layout. DOL `7363de3f9dbfbe199f887fab80337d5a95c13dce7c64f6a78f19f302aabb5aed` with index `e06ef44ef029368624e4b974a23ceea9c91bfb6cfac923d6027904a69a93000e` ran for 300 seconds. It reached 2,623,981 dispatches at 0x001AD2C0, 125 guest vertical blanks and 122 framebuffer copies. The retained sample at copy 112 reported 114 primitives and first pixel RGB 808080. There were 21,801,776 switches and 2,421 reads. A high dispatch count can include polling loops. No nonuniform image was captured.

### Public preview verification

On 2026-12-16 a clean public clone of [fd678a4](https://github.com/Haisom/PS2-to-Wii-Recomp/commit/fd678a4af59821e0eec79902f05dcd96d0318a14) passed 25 Python tests, the C++ overlay profile test and a round trip of 77 English CLI messages. The checkout's Wii runtime was compiled and linked with previously generated private EE objects, IOP sources and a grouping plan from the same authorized input. Rebuilding the full host toolchain from a clean checkout remains unverified.

The plan combined five unit boundaries, leaving 148 code blocks for 153 entry points in 42 banks. DOL `89940896258e975544ae1c7b5d8762354c61036f652e98afc76a88c3f88172cd` and index `3213d1ba6c259e8e9a76e6035cbd12843a91eeb2006ebe327c205d10a3053d04` ran for 300 seconds in Dolphin as a Wii target. The runner checked all 16 destination masks for a vector argument and return across two compiled objects. It saved a complete checkpoint and reported a restored native caller.

The last sample recorded 4,416,013 dispatches at 0x001CB0D8, 135 guest vertical blanks, 132 framebuffer copies, 1,044,791 block switches and 2,741 reads. Copy 128 reported 130 primitives and a gray first pixel. No nonuniform source image or explicit stop was captured. There is still no verified game picture, gameplay loop, audio, save support or control mapping. The compiler's vector ABI warning remains relevant beyond the tested cases.

### Scheduler and display diagnostics

Run 23 used DOL `41c126551d65427382aaac710fceaf7dc7bac9c23bbeafc477d1392f2cf66ca3` and index `ca7405b17fe712ee6a7025435c4caf7fd8538ce41e5d11fa0f68db8e9a15d53e`. A 540-second Wii-target test with 148 native blocks in 43 banks reached 246 guest vertical blanks, 243 copies, 11,684,438 dispatches, 2,583,211 block switches and 6,096 reads. The vector check passed. The retained trace contained no explicit stop or nonuniform picture.

The dispatch burst subsided around guest vertical blank 180. The last complete window there recorded 54,610 thread switches, 10,922 blocking waits and 10,922 wakes, with no semaphore polls. The last blocking thread was 11 and the last signaling thread that woke a waiter was 6, both on semaphore 13. By vertical blank 246 the count had advanced by only 19,119 more dispatches. The 11 retained graphics samples from copies 162 through 242 each recorded one untextured sprite, an unmasked write target and a matching active display at page 0 in pixel format 1. Copy 240 had a gray first pixel. These observations leave the cause of the solid picture unresolved.

Run 24 used DOL `4f867295d6a76a41835f4a84d1a689f75540af1b9ff7fe890bac9fcd9e7ca241` and index `f6f0ea238cf924c84e8e2102c8d29e2e78c1a40ea199fb079ef39a493af10c7b`. The resident loader now caches validated unit metadata. All 148 block placements and sizes matched run 23. The 540-second test reached 287 guest vertical blanks, 284 copies, 11,687,267 dispatches, 2,711,798 block switches and 7,693 reads. The vector check passed. All 14 retained graphics samples had one untextured sprite and matching page zero. Copy 272 had a gray first pixel. No nonuniform picture or explicit stop was captured. Host load varied between runs. These observations cannot establish a gameplay speedup.

Run 25 used the same resident DOL with a 45-bank layout using run 23 observations. Index `54eb6d0380368b9412d37c6b88a451aa4c147f1b86dd76db31eff9db99d4a084` passed host checks for all 148 files, 153 entries and bank bounds in 17 MiB. With the same profile, the planner's estimated conflict weight fell from 6,424 to 5,015 compared with frequency-first placement. The 540-second Wii-target test reached 195 guest vertical blanks, 192 framebuffer copies, 11,680,334 dispatches, 2,421,748 block switches and 3,352 reads. The vector check passed and the trace recorded restoration of an evicted caller. Copy 192 had a gray first pixel and no nonuniform picture or explicit stop was captured. Runs 24 and 25 reached different guest intervals, so the read totals cannot establish a speedup.

### Native code traffic and disc activity

Runs 26 and 27 used diagnostic DOL `082e8f58588028727d86947119eebe2ce1d6eb45876bc965eab41d94201d2a7c` with the same 148 blocks. The new counters sample every 16 guest vertical blanks.

| Run | Banks | Seconds | Guest vertical blanks | Copies | Dispatches | Overlay reads | Index SHA-256 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 26 | 45 | 900 | 272 | 269 | 11,686,178 | 5,970 | `5065c76a317273e4cdf9e760024410762663a1f261f88e96ce21cb35fc8638a1` |
| 27 | 43 | 780 | 357 | 354 | 11,692,530 | 10,390 | `967ea09d8f88074cf9dcea2f98286318b6f419fc4d198e377e8afb6a91e24167` |

From vertical blanks 208 to 272, run 26 averaged 34 native code loads and 18,313,452 bytes per vertical blank. Run 27 averaged 39 loads and 19,145,520 bytes from 272 to 352. In each window the disc counters stayed at 197 reads and 10,651,873 bytes with zero short reads. The main thread slept while threads 5, 6, 8, 9 and 10 continued to run. Both passed the vector check. Neither trace contained a nonuniform source picture or an explicit stop. At the only common retained checkpoint, vertical blank 272, the dispatch totals differed by 17. The strict comparison rejected the pair. These figures describe separate intervals and do not establish a speedup.

### EE translation granularity

On 2026-12-17 the default 16 KiB output matched all 168 generated files from a rebuild of the preceding source at `a086b1c`. An older saved translator omitted optional diagnostic hooks in 166 units. Removing only those hooks from the comparison accounted for every difference. The smaller units preserved all entry addresses in the larger units. An offline check matched the entry arrays to the emitted dispatch cases and resolved the direct call targets at all three sizes.

| PS2 address span | Units including resident code | Entry addresses | Direct calls checked |
| --- | ---: | ---: | ---: |
| 16 KiB | 166 | 127,568 | 19,994 |
| 8 KiB | 329 | 127,914 | 20,909 |
| 4 KiB | 656 | 128,512 | 22,068 |

The 4 KiB translation compiled to 657 PowerPC objects totaling 107,712,372 bytes with devkitPPC GCC 16.2.0. All 1,051 warnings concerned the vector calling convention. The overlay plan contains 606 separately loadable units. The 8 KiB translation has only source checks.

### 4 KiB Wii diagnostics

Run 28 used DOL `d7787a81eb1c0b79b15171c88c654caf9d22a16431571fd774d42303a1b01a92` and index `1746108fbd855418da321aa568837cff5d34ac157d5ae37667c9de007a38cc7d`. The 606 linked blocks totaled 75,435,176 file bytes. All payloads, entry offsets and bank extents passed host checks. Static calls guided placement across 129 banks in the 17 MiB reservation.

The 480-second test reached 232 guest vertical blanks, 229 framebuffer copies, 11,683,857 dispatches and 19,883 overlay reads. The vector check passed and the trace retained every expected I/O checkpoint from 16 to 224. At 224 it recorded 198 disc reads, 10,684,641 bytes, zero short reads and a gray first pixel. The profile covered 232 blocks and did not report truncation. No nonuniform picture or explicit stop appeared. The disc and dispatch totals differ from the 16 KiB runs. Do not infer equivalent execution or a speedup across unit sizes.

Run 29 used the same DOL and unit grouping with index `999adcd644f169ddbe5aba6091e468a90a0c7a335bf9a94f95a2594a59c4aa8d`. This 154-bank placement used the run 28 reuse profile with the original size allowance. It reached 332 guest vertical blanks, 327 copies, 11,690,745 dispatches and 247 overlay reads in 480 seconds. The vector check passed. Copy 320 had a gray first pixel. No nonuniform picture or stop was recorded.

The comparison matched 11 checkpoints from vertical blank 16 through 176, including disc counters and dispatch counts. At 176, after 10,785,245 dispatches and 155 disc reads, placement reduced cumulative code loads from 12,700 to 212 (98.3%) and code bytes read from 746,596,168 to 17,632,200 (97.6%). Later samples diverged. The count stayed at 247 in run 29 from vertical blank 208 through 320. This measures code traffic in the diagnostic. It does not establish a frame rate or gameplay speedup.

Run 30 used the same DOL and run 28 profile, this time including all 606 linked sizes. The 209 banks in index `83454ab7622be6379886c8c07b1b6ec1486ea94275eda7df2617c936d5855bfa` fit in 17 MiB. All 20 checkpoints matched run 29 through vertical blank 320. Cumulative traffic fell from 247 loads and 22,348,544 bytes to 232 loads and 19,409,496 bytes. All 232 distinct blocks in the retained reuse profile had been loaded exactly once. Over 480 seconds the test reached 332 guest vertical blanks, 327 copies and 11,690,751 dispatches. The vector check passed. The picture remained uniform with no explicit stop reported.

Run 31 grouped three closely coupled units using the run 29 profile and a threshold of 5,000,000 reuses. The resident sources and DOL were unchanged. Index `b8346b88fe71f2e5758f2a5c4667f867beccf58d92c1b226bfa55e9ba057e319` placed 606 entries in 604 blocks and 152 banks using the grouping hint. The 480-second run reached 361 guest vertical blanks, 356 framebuffer copies, 11,693,074 dispatches and 245 overlay reads. The vector check passed. All 20 retained draw samples showed a single untextured sprite. From vertical blank 208 through 352 the main thread was sleeping at each retained sample. The trace contained no explicit stop or nonuniform image. Different grouping prevents a direct placement comparison with runs 28–30.

### Thread and device diagnostics

Run 32 added sleep and wake history with reuse profiling disabled. DOL `c3bbe68a6075256023ddf1cf9d03fc370e95a34a0974060451f760cd79b4858e` and index `3e9544dae00a5421d7593e8f6fa501228fd38c070564621c4ffc716c49c75405` kept the 606 sizes and placements of run 30. The 900-second test reached 726 guest vertical blanks, 721 framebuffer copies and 11,720,591 dispatches. The vector check passed. No explicit stop or nonuniform image appeared.

At vertical blank 720 the main thread's recorded sleep dated to vertical blank 3. No corresponding wake request was observed. Other threads continued waking. Thread 6 recorded 2,724,836 system calls over the preceding 16 vertical blanks, including any calls from interrupt handlers. The last was SignalSema. The cumulative disc and code counters were unchanged from vertical blank 208 at 197 reads and 232 loads. The samples alone cannot show whether the main thread should be woken.

Run 33 used the experimental [IR profile](wii-input/profiles/SCUS-97472-ir.json), DOL `7df9c5f79e51c5952824c7a202f8b01135cddee948bf90bf09642442ebdbc634` and index `27233059aa4b511dcc39ec0e0ecda9b5f35c4885cf9ead3684d60e5734b8d47c`. All 611 staged files passed SHA-256 readback. In 420 seconds the runner reached 319 guest vertical blanks and 314 framebuffer copies with no explicit stop or nonuniform picture. The vector check passed. The runner confirmed loading the profile, automatic primary controller selection and IR mode. It reported a Remote connection in the isolated Wii test, with no valid IR signal. This does not verify aiming, physical controller input or any gameplay action.

Run 34 used the default controls, DOL `b673f88eb5c73fd83449821725ce00f9039fcacdcf46654d05517d15fa93edf8` and index `6974d48f4cfe973076bc61c9c8d9f544e04b97ede1e7dfb4b468dce427c925f1`. The 390-second test reached 294 guest vertical blanks, 289 framebuffer copies and 11,688,037 dispatches. The vector check passed. The last sampled color remained gray. There was no explicit stop.

In the 16 vertical blanks ending at 288, semaphore 13 recorded 908,336 waits, 908,336 signals and zero blocks. The last waiter and signaler were both thread 6. Threads 2, 3 and 4 waited on separate semaphores. SIF samples at 256 and 288 showed no queued requests. The last recorded wake of thread 11 came from thread 9 at vertical blank 196. Thread 11 slept again 77 guest cycles later. Disc reads and code loads reached 197 and 232 respectively by 208 and then remained constant through 288.

Offline correlation of that sleep return address against the manager module yielded one possible load base with a matching second thread entry. Resource-loading calls precede the sleep site in the file. Execution order, pending work and the cause of the uniform picture remain unverified.

### Resource worker and graphics completion

Runs 35 and 36 used DOL `c8d2274a97a39cec0dc3e1606b0b52a0bfa0c921fec2dca9e3be4b69e0f6a02e` and index `353c9608c1bdddd32f58ce80275aa430b4d59957b6882fc9858020e60d09bc30`. Run 35 ended at guest vertical blank 167 after 450 seconds, before any requested snapshot. Run 36 reached 742 vertical blanks and 737 framebuffer copies in 1,060 seconds. Both passed the vector check. Neither captured a nonuniform picture.

The private memory samples at 176 and 192 showed work in progress. At 208 and 272 there was no active request and all five queues were empty. The previous request had a completion marker. Both the entry and the sleep return address of thread 11 resolved to the inferred module base at 272. A separate stage script was waiting for three graphics completions. The registered callback's counter was zero at all four samples. The Wii runtime read DMA headers and VIF commands in host byte order, which misread a transfer referencing a graphics completion packet. Verify the correction in a separate native build.

Run 37 used DOL `402cc7bba0f44424fae1ea52b7ea677e9caa6b3c7e3ddfcd628f4df1b7465cc6` and index `70331fa62fc9dd7b6200fa81f37c80d5e4b4bd22d40209c63fd69a7450d82103`. The runtime decoded little-endian DMA, VIF and GIF fields while preserving raw bytes for forwarding. No scheduler override or game patch was used. The 670-second Wii test reached 277 guest vertical blanks and 272 framebuffer copies. The vector check passed. No explicit stop occurred.

The completion counter reached 125 at guest vertical blank 192, 141 at 208 and 205 at 272. The stage flag reached its completed state by 272. Disc reads rose from 197 to 220 with no short reads. At copy 258 the runner recorded 149 draws, 53 textured, and 277 cumulative FINISH writes. The first nonuniform 512×448 image contained only three nonblack pixels. It was insufficient to identify a screen. Code traffic also increased with the new workload, from 569 loads at 256 to 825 at 272.

Runs 38 and 39 used DOL `637ee0db3535474e9c0d3ee849bda41439122d74a2d097c9f46baccee1c1d243` and index `3ecae7d4a3058f517ef9a3f5e85e8381e5082f9b6c74c12820aff741a7341751`. Both passed the vector check. Run 38 reached 344 guest vertical blanks and 339 copies. A six-copy capture interval showed a small loading indicator near the lower right. All 16 follow-up captures were used by copy 119.

Run 39 increased the interval to 20 copies and reached 397 guest vertical blanks and 392 copies. Copy 243 showed the indicator. Copy 263 was the first retained picture with an identifiable memory-card prompt. The text was scrambled in all five prompt samples. At guest vertical blank 384 there were 220 disc reads, zero short reads and 2,617 overlay loads.

**First readable interface, 2026-12-18.** Run 40 used DOL `ef25b38977acb8fea6644dddcf06ac187fa5f63d72dc3d73cb2d7bd15e1302cd` and index `a4963314f5a44f4b35e54bc901ed31cfd5385fae50e98d6fb59e46a8a3939139`. The runtime preserved PS2 byte order in shared graphics memory, including when texture indices and wider pixels use the same bytes. The strict build linked 606 native overlays. The 1,050-second diagnostic reached 334 guest vertical blanks and 329 copies. The vector check passed and no explicit stop was recorded. At guest vertical blank 320 there were 220 disc reads, no short reads and 1,593 overlay loads.

With an 18-copy interval, visual inspection of source copy 311 confirmed a readable missing-memory-card message and two choices. The capture precedes final video output. No choice was exercised. This does not verify a physical Wii display, storage, player input, 3D rendering, sustained speed or gameplay.

**Button diagnostic, 2026-12-18.** Run 41 used DOL `d4af615a9e5f3182aa8883cb1a0245ce01972ad8e270d0dd7f497a26dd2dfc39` and index `908cf488250b37e5c5527a0dec24d65db165b3eb2bd548ecf06c2a985f85dab3`. The strict build linked 606 overlays. The isolated 1,220-second run reached 351 guest vertical blanks and 346 framebuffer copies. The vector check passed. At 336 the runner had 220 disc reads, no short reads and 1,849 overlay loads.

Use the run 40 layout with the updated diagnostic, default input settings and `--press 278 down 4 --press 298 cross 4 --picture-interval 20 --ee-frames 272 288 304 336`. The runner observed a Remote connection sometime during startup or execution. At both synthetic presses and both releases (vertical blanks 278, 282, 298 and 302), the primary controller was disconnected and its pad mask was zero. Source copies 263, 283 and 303 all showed the original selection. This attempt provides no evidence of how the game would handle a delivered button. The disconnect cause is unknown.
