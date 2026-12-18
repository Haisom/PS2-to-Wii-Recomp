# Project glossary

Use **Ctrl+F** or **Cmd+F** to find an abbreviation, command or report field. The definitions describe how this project uses each term. For current results, see [Compatibility](COMPATIBILITY.md). For the steps to reproduce them, see the [build handoff](PROJECT_HANDOFF.md).

[Progress](#progress) · [Disc and files](#disc-and-files) · [Processors](#processors) · [Building](#building) · [Memory and loading](#memory-and-loading) · [Threads](#threads) · [Graphics](#graphics) · [Reports](#reports) · [Controls](#controls) · [Collaboration](#collaboration)

## Progress

Imagine reading **“The DOL reached `boot_complete` and copied 100 frames.”** The Wii test program finished starting up and copied pictures to the display buffer 100 times. All 100 pictures could be the same gray screen. Open a private capture to check the image. To check playability, someone still needs to control the game.

| Term | Plain English |
| --- | --- |
| Recomp, recompilation | Convert instructions written for one processor into code another processor can run. Here the destination is the Wii’s PowerPC processor. |
| Native | The Wii processor runs the compiled instructions directly. Some of the original system’s services need new Wii implementations. |
| Conversion core, adapter | The core handles common work such as reading discs. An adapter adds rules for one title, such as how to unpack its resources. |
| Research preview, experimental | Work is open for collaboration while major features remain unfinished. |
| Scaffold, stub, prototype | A scaffold provides structure. A stub stands in for missing behavior. A prototype tries an approach on a limited case. |
| Diagnostic, probe, runner | The diagnostic is an instrumented Wii program. The runner starts translated code and records events. The probe tools set up a test and read back its results. |
| Built, linked | The tools produced output and joined the code together. A separate run checks what the program actually does. |
| Boot, `boot_complete` | Boot means startup. The marker records the runner reaching its own startup checkpoint. The game may still be loading. |
| Recognizable picture | A person can identify game content in a capture. Record any missing elements or rendering errors, even if the screen is recognizable. |
| Gameplay loop, playable | A player can carry out representative actions, see the game respond and continue playing. The project requires native execution and checks of the claimed controls. A menu alone falls short. |
| Verified, unverified, unsupported | Verified means a specific check established the claim. Unverified means evidence is missing. Unsupported means the required path or feature is currently unavailable. |
| Baseline, regression | A baseline is a recorded point of comparison. A regression is behavior that got worse after a change. Compare equivalent workloads. |

## Disc and files

The usual path is **disc image → boot file and modules → translated C++ → PowerPC objects → Wii executable and extra code files → private test**. Each step can succeed even when a later one fails.

| Term | Plain English |
| --- | --- |
| ISO, ISO-9660, sector | An ISO is a file containing a disc image. ISO-9660 describes how files and folders are arranged. A sector is one chunk read from the disc. The reader supports specific layouts. |
| `SYSTEM.CNF`, `BOOT`, `BOOT2` | A text file on the disc and the settings the converter checks to locate the starting program. |
| Boot argument, title ID, region | The boot argument identifies what to start. A disc identifier such as a `SCUS` serial helps distinguish releases. Profiles can require the complete boot string including its version. |
| ELF | Executable and Linkable Format. The PS2 boot program uses this container. The Wii build also produces an ELF during linking. The processor and contents depend on the build stage. |
| Module, candidate, loader | A module is a separate piece of code or data. A candidate looks relevant during inspection. The loader places it in memory when needed. |
| XFF, XFF2 | A module format encountered inside the source being studied. The tools use XFF2 metadata to relate file offsets to addresses in a running program. |
| IRX | A loadable PS2 I/O processor module. Modules may depend on services exported by other modules. |
| Import, export, symbol | A symbol names a function or data item. An export makes it available. An import requests it from elsewhere. |
| Relocation, base, offset | Relocation adjusts stored references for a module’s actual location. An offset is the distance from a starting address, called the base. |
| Resource, asset | Data used by code, such as a texture, sound or level description. Keep all extracted resources private. |
| BIOS, NAND, firmware | BIOS refers here to PS2 system software. NAND is the Wii’s internal flash storage. Firmware is software supplied with a device. Keep system dumps outside Git. |
| SD, FAT32, `sd.raw` | The private test uses a file acting as an SD memory card. FAT32 describes how files are stored inside it. The game’s own memory-card service is a separate feature. |
| CRC, CRC32, SHA-256, digest | A CRC is a quick check for data errors. CRC32 uses 32 bits. SHA-256 produces a longer fingerprint, or digest, used here to match exact files across stages. |

## Processors

| Term | Plain English |
| --- | --- |
| PS2, EE, R5900 | The PlayStation 2’s main processor is the Emotion Engine. Its R5900 CPU core runs the main instruction stream. |
| IOP, I/O | The Input/Output Processor handles work such as disc and device services. I/O means moving data into or out of a system. |
| VU0, VU1, microprogram | The PS2’s two Vector Units operate on groups of numbers. Small programs for these units can perform work such as transforming geometry. |
| IPU, SPU2 | The Image Processing Unit helps process compressed images and video. SPU2 is the PS2 sound processor. |
| Wii, PowerPC, PPC | The target console and its processor family. PPC is short for PowerPC. |
| Host, guest, target | Build instructions call the development computer the host and the Wii the target. Runtime code calls the original PS2 state the guest and the machine executing the compiled code the host. |
| Instruction, opcode, register | An instruction tells a processor to do something. Its opcode identifies the operation. A register holds a small value close to the processor. |
| PC, RA, `JAL` | In traces, PC is the program counter, an instruction address. RA holds a return address. Jump and Link calls code and saves where to return. In build instructions, PC can also mean a personal computer. |
| Branch, caller, callee | A branch changes which instruction runs next. In a function call, the caller asks the callee to do work and return. |
| Address, `0x`, bit mask | An address identifies a location. `0x` marks hexadecimal numbers, so `0x10` equals 16. A mask selects particular bits of a value. |
| Byte order, endianness | Multi-byte values have an order in memory. The PS2 stores `0x1234` as `34 12` (little-endian). The Wii stores it as `12 34` (big-endian). Misreading the order can change a command or scramble pixels. |
| Vector, lane, ABI | A vector groups values into lanes. The Application Binary Interface specifies how compiled pieces pass and return values. A compiler warning about vector arguments concerns this agreement. |

## Building

| Term | Plain English |
| --- | --- |
| Frontend, CLI | The command-line interface is the text-based entry point. Run `python ps2wii.py --help` for the frontend’s commands. |
| `inspect`, `extract-candidates` | The frontend reads the disc layout or copies likely runtime files into private storage. The probe’s own `inspect` reads back a test instead. |
| `translate-game`, `build-diagnostic` | The former translates source code paths. The latter coordinates extraction, translation, compilation, code placement and a Wii diagnostic build. See [Build and use](README.md#build-and-use). |
| AOT, strict AOT, `STRICT_AOT=1` | Ahead-of-time translation prepares code before it runs. Strict mode requires a compiled path. A missing or changed path must stop with a diagnostic. |
| Interpreter, emulator, fallback | An interpreter decodes original instructions as they run. An emulator reproduces a machine’s behavior. Neither is an allowed fallback for missing PS2 code in the delivered Wii program. |
| Dolphin | An optional Wii test environment on the development computer. It runs the generated Wii executable. Physical Wii behavior still needs a hardware check. |
| `eerecomp`, `ioprecomp`, `vurecomp` | Tools for translating the main CPU, I/O processor and vector programs respectively. Finding one program does not cover later code loaded at runtime. |
| Root, reachable code, entry | A root is a starting point for finding code. Reachable code can be followed from a known start. An entry gives the runtime a place to call compiled code. |
| Code generation, C++20, object (`.o`), linker | The translator emits C++ source. A compiler supporting the 2020 C++ standard produces object files. The linker combines them and resolves references. |
| CMake, Make, GCC, Clang, `CXX` | CMake prepares build files. Make runs build rules. GCC and Clang are compiler families. `CXX` selects a C++ compiler in the build. |
| SDK, devkitPro, devkitPPC, libogc | A software development kit provides tools and libraries. devkitPro supplies the PowerPC cross-compiler toolchain and libogc, a library for console services and devices. |
| Cross-compilation | Building code on one machine to run on another. Here the computer produces PowerPC instructions for Wii. |
| DOL, `BOOT.DOL` | The native Wii executable format and the staged executable’s filename. A diagnostic DOL can depend on additional private files. |
| DLL, `PATH`, environment variable | A DLL is a Windows library loaded as needed. Environment variables supply settings to programs. `PATH` tells the shell where to look for commands. |
| `build-state.json`, manifest | A build record tracks stages. A manifest lists expected files or settings, often with checksums. They help identify which inputs produced a result. |

## Memory and loading

| Term | Plain English |
| --- | --- |
| RAM, KiB, MiB, GiB | Random-access memory is working space. A KiB is 1,024 bytes, a MiB is 1,024 KiB and a GiB is 1,024 MiB. MB generally means one million bytes. |
| MEM1, MEM2 | Wii main memory regions. The runner uses part of MEM2 for code loaded on demand. These are distinct from the graphics chip’s embedded framebuffer. |
| Resident, static, dynamic | Resident code stays in memory. A static link connects code at build time. Dynamic loading brings in more code while the program runs. That code can already be compiled. |
| Translation unit, `--ee-unit-kib` | A generated piece of code covering a range of PS2 addresses. A 4 KiB source range can produce a much larger PowerPC binary. |
| Chunk, block, overlay | A loadable file of native code. `--units-per-chunk` controls grouping. Here an overlay is code that shares memory with other code over time. |
| Slot, bank, placement | The slot is memory reserved for overlays. Banks divide it into regions. Placement decides which bank holds each block. |
| BSS, extent, alignment | BSS is space for data that starts at zero. The linked extent includes memory needed beyond the file’s contents. Alignment keeps addresses on required boundaries. |
| Index, `OVERLAYS.IDX` | A directory of blocks, sizes, locations and entry points. Use the index that belongs to the same build. |
| Dispatch, lookup, direct call | Dispatch sends execution to the compiled code for a guest address. A lookup finds that entry. A direct call can use a known destination. A dispatch can run many instructions. |
| Hit, eviction, reload, caller restore | A hit finds a block already in memory. An eviction replaces it. A reload reads it again. A suspended caller may need its block restored before returning. |
| Placement profile, reuse pair | A profile records how blocks are used. Frequent transitions between two blocks can suggest placing them in separate banks to avoid repeated reloads. |
| `PS2WII_REUSE_PROFILE=0` | Switches off collection of new reuse data. The build can still use a previously collected placement profile. |
| Input profile vs. placement profile | An input profile maps buttons and sensors. A placement profile guides memory allocation. A temporary Dolphin profile holds separate test settings. |

## Threads

| Term | Plain English |
| --- | --- |
| Thread, worker, scheduler | A thread is a sequence of work. A worker might load resources. The scheduler chooses which ready thread runs next. |
| Kernel, system call, LWP | The kernel manages tasks and system services. Code asks it to do work through a system call. LWP is libogc’s lightweight threading interface. |
| Semaphore, wait, block, signal, poll | A semaphore counts available permissions. A wait can succeed immediately or block until one is available. A signal releases one. A poll checks without waiting. A million waits can include zero blocks. |
| Sleep, wake, queue | A sleeping thread pauses until woken. A queue holds pending work. An empty queue can mean the worker finished its job. |
| Asynchronous, callback, interrupt | Asynchronous work can finish later. An interrupt signals an event. A callback is code registered to run in response. Check both the event and the response. |
| SIF, RPC | The Subsystem Interface connects the EE and IOP. A remote procedure call asks the other processor to run a service. Here “remote” is inside the console. |
| `FILEIO`, `LOADFILE` | Services for file operations and loading programs or modules. A request may finish after the requesting thread has paused. |
| DMA, DMAC, tag, chain | Direct Memory Access transfers data without code moving every word individually. The DMA controller follows tags that describe transfer sizes, addresses and links to the next tag. |

## Graphics

| Term | Plain English |
| --- | --- |
| GS, GPU, GX | The Graphics Synthesizer is the PS2 graphics processor. GPU is the general term. GX is the Nintendo graphics interface available to Wii software. |
| VIF, `DIRECT`, `MPG` | The Vector Interface handles a command stream. `DIRECT` sends data toward the graphics system. `MPG` uploads a vector microprogram. |
| GIF, `XGKICK` | The Graphics Interface passes packets to the GS. A VU1 program can use `XGKICK` to send a packet. In these traces GIF refers to hardware. |
| `FINISH` | A GS command asking for a completion signal. A write, an interrupt and the game’s response are three separate events. |
| Draw, primitive, sprite | A draw asks the renderer to paint a shape. A primitive is a basic shape such as a triangle. A PS2 sprite is a rectangle that can have a texture. |
| Texture, texel, palette, CLUT | A texture supplies image data for drawing. A texel is one texture element. Indexed textures store numbers that select colors from a palette, also called a color lookup table. |
| VRAM, page, pixel format | Graphics memory holds images and related data. A GS page covers 8 KiB. A pixel format defines how bits there represent colors, depth or palette indices. Different views can share bytes. |
| Rasterizer, software rendering | The rasterizer turns shapes into pixels. A software rasterizer performs that work on the CPU. Native CPU code alone gives no guarantee of rendering speed. |
| Draw target, display page, framebuffer | The renderer writes into a target. The display reads from a selected area of graphics memory. The framebuffer holds the pixels of a picture. The areas can differ while a new picture is being drawn. |
| EFB, XFB | On Wii the embedded framebuffer is local to the graphics hardware. An external framebuffer in main memory supplies the image for video output. |
| Bandwidth, peak, sustained | Bandwidth is data moved per second. Peak is a theoretical limit. Sustained is the measured rate over time. Compare the same kind of transfer on both machines, such as reads from main memory. |
| Blending, pass, readback | Blending combines colors. A pass is one stage of drawing. Readback retrieves data already rendered. Repeated full-screen passes and copies can cost more than the original drawing. |
| RGB, alpha, depth | Red, green and blue describe color. Alpha often controls transparency. Depth helps decide which surface is visible. |
| Display request, copy, presentation | A request asks to display a picture. The runner counts a presentation when it copies pixels into the Wii framebuffer. Repeated or uniform pictures count too. |
| VBlank, guest vertical blank | A video timing event between refreshes. The runner tracks the original system’s timing. Several events may occur without a new picture. |
| FPS, frame time, frame pacing | Frames per second measures a rate over real time. Frame time measures the time for one frame. Pacing describes how evenly frames arrive. Guest VBlank counts alone cannot establish FPS. |

## Reports

See [Reading a diagnostic trace](PROJECT_HANDOFF.md#reading-a-diagnostic-trace) for sampling rules and the [probe commands](README.md#testing-a-generated-wii-diagnostic) for private runs.

| Term or field | What to look for |
| --- | --- |
| `wii_probe`, `init`, `stage`, `run`, `inspect` | Create a private test card, prepare a build, run its Wii executable and export results. **Export before restaging.** Staging clears earlier test records. |
| Trace, checkpoint, ring buffer | A trace records events. A checkpoint saves a sample. A ring buffer reuses space, so older events can disappear from a long run. |
| `observations.json`, `last_sample` | The private summary and the last retained counters. A last sample may precede the actual end of the process. |
| `runner_boot_observed`, `static_dispatch_observed` | The retained trace shows the startup marker or entry into resident translated code, respectively. A missing marker can also mean it rolled out of the trace. |
| `vector_call_masks_passed` | A test passed vector values across compiled files with selected lanes enabled. It checks one calling convention, with limited coverage of vector behavior. |
| `execution_windows`, `dispatches` | Periods measured in returns from translated execution. Compare the same intervals when investigating thread scheduling. |
| `activity_samples`, `guest_vblanks` | Samples at intervals of 16 guest vertical blanks. Disc and code-load totals are cumulative. Thread activity covers the interval. |
| `sleep_events`, `semaphores`, `services` | Look here for thread sleep and wake requests, wait and signal counts, and service activity. Check who made a request and who received it. |
| `disc_reads`, `disc_bytes`, `short_reads` | Reads requested, bytes received and reads that returned less than requested. Zero short reads cannot prove that a game requested the right files. |
| `overlay_loads`, `overlay_bytes`, `overlay_memory_bytes` | Successful loads, cumulative bytes loaded and a list of memory sizes required per block. Loading the same code twice adds to the first two counters. |
| `overlay_return_observed`, `overlay_caller_restored` | Evidence of returning from a loaded block and of restoring a displaced caller. These are separate checks. |
| `overlay_profile_disabled`, `overlay_profile_truncated` | Reuse collection was switched off, or the profile exceeded its recording capacity. Check this before using a report for placement. |
| `compare-loads` | Compares code traffic at matching checkpoints. A drop in reads with matching work is useful evidence. Measure elapsed time separately to establish a speedup. |
| `draw_samples`, `finish_samples` | Draws since the preceding copy, including textured draws, and cumulative writes to the graphics completion register. A draw can be hidden or outside the visible area. |
| `display_request_consumed`, `framebuffer_copy_observed` | The first flag records handling a request. The second records a successful framebuffer copy. Check the picture separately. |
| `source_picture`, `first.bmp`, nonuniform | The first captured source picture with more than one color. Even one different pixel qualifies. It is captured before the final Wii display output. |
| `followup_pictures`, `--picture-interval` | Later nonuniform pictures spaced by a minimum number of copies. The digits in `frNNNNNN.bmp` give the copy number. |
| `--ee-frames`, `ee_snapshots`, `EES1` | Optional samples of thread state and EE memory at selected guest VBlanks. `EES1` identifies the private file format. A snapshot cannot resume the game. |
| `ram_offset`, `missing_snapshots`, `snapshot_errors` | Where memory begins in the file, requested samples absent from the export and problems reading or validating a sample. |
| `xff_trace`, `entry_base_matches`, `ra_base_matches` | Relates thread addresses to possible modules. Agreement between the entry and return address strengthens the match. Confirm it against the loaded memory. |
| `stop_reports`, time limit | Explicit runtime stops and the test’s wall-clock deadline are different. An empty stop list alone cannot rule out a hang. |

## Controls

These are [input profile](wii-input/README.md#per-title-controls) options and device terms. See the compatibility report for actual tests.

| Term | Plain English |
| --- | --- |
| Input bridge, pad, mapping | The bridge turns controller readings into a common state. A mapping assigns those readings to PS2 controller (pad) actions. |
| `--input-profile`, `CONTROLS.BIN` | Select a JSON file when staging. The tool converts it into a small binary file for the runner and checks the boot argument. |
| `primary`, port, channel | The primary device normally controls player one. A port is a player slot. A channel is how the Wii identifies a connected device. |
| Wii Remote, Nunchuk, Classic Controller, GameCube pad | The Remote can use expansions such as the Nunchuk or Classic Controller. A GameCube pad uses a separate input path. The expansion type matters because some button codes overlap. |
| IR, IR Buster | Infrared pointer aiming. “IR Buster” is the project’s requested aiming behavior. The current bridge can map a valid pointer position to a stick. Aiming at an exact point in the game world needs separate checks. |
| MotionPlus, gyro, calibration | A gyroscope measures rotation rate. `center` gives the resting reading and `span` scales movement to stick deflection. A negative span reverses the axis. |
| `aim`, `stick`, `ir`, `motion_plus` | Select how to drive the right stick. An unavailable sensor reading leaves the physical stick in use. |
| Wii Zapper, `zapper_trigger` | A shell holding the Remote. The profile can map its B trigger to a chosen action. It has no separate electronic input. |
| Balance Board, `balance_board` | The board measures load at its corners. Differences between sides can control the left stick. |
| `input_profile`, `signals_seen` | A report of loaded settings and observed signals. Check separately for a connected device, valid sensor data and the intended action in gameplay. |
| `--press`, `button_pulses` | A [diagnostic button press](PROJECT_HANDOFF.md#checking-a-menu-with-diagnostic-inputs) is scheduled by guest vertical blank. The report records changes in the requested buttons and the resulting pad state. It cannot prove the game responded. |
| `requested_mask`, `pad_mask` | The first number identifies the synthetic input before mapping. The second identifies buttons sent to the PS2 pad service, including live input. Their bit positions can differ. |

## Collaboration

| Term | Plain English |
| --- | --- |
| Vibe coded, AI-assisted | The maintainer describes the project as **vibe coded** because AI coding tools help turn requests and feedback into changes. Contributors can write all their code by hand, use AI, or mix the two. Everyone reviews their work and explains what they tested. |
| Git, repository, GitHub | Git records file history. A repository (repo) contains tracked files and their history. GitHub hosts the public copy and collaboration tools. |
| Commit, branch, `main`, pull request (PR) | A commit records a change. A branch is a line of development. A PR proposes merging changes into another branch, usually `main`. |
| CI, GitHub Actions, workflow | Continuous integration runs automated checks. A workflow is a recipe for those checks. [Our workflow](.github/workflows/synthetic.yml) uses public source and synthetic inputs. |
| Synthetic test, fixture, assertion | A fixture supplies controlled example data. Synthetic data is made for the test. An assertion checks an expected result. Passing these checks leaves private game behavior untested. |
| Artifact, private output | A file produced by a build or run. Keep game-derived code, binaries, media, memory dumps and private logs outside the repository. See [Contributing](CONTRIBUTING.md). |
| Upstream, vendored, third party | Upstream is the original project supplying a dependency. Vendored means a copy is included here. See [Third-party notices](THIRD_PARTY_NOTICES.md) for attribution and licensing. |
| REA, Ghidra, disassembly | Reverse Engineer Anything and Ghidra are optional analysis tools. Disassembly shows machine instructions in a human-readable form. See [research plans](ROADMAP.md#optional-rea-research-and-contributions). |
| Localization, catalog, JSON, UTF-8 | Localization adapts the converter’s interface to another language. A catalog pairs messages with translations. JSON structures those pairs and UTF-8 encodes the text. |
| Placeholder, fallback, `PS2WII_CATALOG` | A placeholder marks a value inserted later, such as `{address:#010x}`. Keep its name and formatting intact. The environment variable selects a catalog. Missing translations use English. |
| Crowdin, Weblate | Services that help people translate together. [Catalog exchange](README.md#translating-the-converter) imports converter messages between commands. Game text is outside this workflow. |

If a term is missing, add it near related terms and include the spelling used in the code or report. Use a synthetic example when a definition needs one.
