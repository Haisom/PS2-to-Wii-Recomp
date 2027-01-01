# The Wii runner with GX

A recompiled PS2 title as one Wii program. The main processor's code is translated ahead of time, the runtime in
`third_party/ps2-native-recomp` supplies the rest of the PS2, and the Graphics Synthesizer is replaced by a renderer on GX.
It comes from [tekken5-wii](https://github.com/wize-logic/tekken5-wii) by wize-logic.

It stands beside the strict runner in `wii-runner/`. Both use the same runtime and recompiler:

| | `wii-runner/` | `wii/` |
|---|---|---|
| Drawing | software rasterizer | GX |
| Main processor's code | translated only, large games in overlays read from storage | translated only, all in memory (MEM1 and MEM2) |
| I/O processor's code | translated only | interpreted, its hot blocks as C++ (`tools/iopblocks`) |
| Vector programs that were not translated | stop the run | interpreted |
| Runs on a PC | no | yes: `ps2check`, also on big-endian PowerPC |

The I/O processor and missing vector programs still go through interpreters here. A finished conversion must not depend on
them (see `CONTRIBUTING.md`).

Nothing from a game is committed: no disc files, generated code, dumps or frames.

## Layout

| Path | What |
|---|---|
| `wl/` | modules of [WiiLibs](https://github.com/wize-logic/WiiLibs) |
| `gs/` | the Graphics Synthesizer on GX, behind the runtime's drawing interface, and the strips GX moves itself (`vu_strips.hpp`), and bent vertices in paired singles (`vu_bend.hpp`) |
| `iop/` | the sound chip's mixing in paired singles |
| `host/` | the runner (`main_wii.cpp`), its launcher, the PC checker (`check_main.cpp`), the disc reader, the linker script. `title.hpp` is what a title's own code is to the runner |
| `loader/` | the small `boot.dol` the Homebrew Channel starts, which loads the runner |
| `receiver/` | the app that takes one program after another over the network, from [XI on Anything](https://github.com/wize-logic/xi-on-anything), its code unchanged |
| `cmake/` | build helpers. `Ps2Title.cmake` has `ps2_add_title`: a runner from a translation and, if there is any, a title's code |
| `tools/` | assembler wrapper, disc and profile tools, runs in Dolphin and on a Wii |
| `games/<title>/` | code of your own for one game; none is included |

## Building

The development container (`docker/Dockerfile`) has every tool. `<game>` is `-DPS2_GENERATED=<folder>`, the folder
`eerecomp` and `vurecomp` wrote.

    cmake -S wii -B build/host -G Ninja <game>                                                          # this machine
    cmake -S wii -B build/be -G Ninja -DCMAKE_TOOLCHAIN_FILE=wii/cmake/powerpc-linux-gnu.cmake <game>   # big-endian, under QEMU
    cmake -S wii -B build/wii -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Wii.cmake <game>         # the Wii

The PC builds make `ps2check`, which runs a disc image without a window and writes its frames:

    build/host/ps2check --disc game.iso --frames 600 --frames-dir out --frame-every 60

`PS2_GS=soft` (its default) draws with the software rasterizer, `PS2_GS=gpu` with GX drawn in software, so the two can be
compared. The Wii build makes `ps2wii.dol` and `ps2wii_loader.dol`.

`-DPS2_RAM_PAGES=OFF` is needed for Dolphin without its MMU option: by default main memory is mapped by pages, with the ones
a frame uses in MEM1.

## From a disc to generated code

1. `python3 ps2wii.py scaffold game.iso -o work` takes the boot program out of the disc (`disc.py iso` first makes an ISO of a
   CD dumped as BIN and CUE).
2. `eerecomp work/assets/game.elf --out generated` translates it, and `vurecomp <an empty folder> generated` writes an
   empty table of vector programs (both are built with CMake from `tools/`). Build `ps2check` with that folder.
3. A game sends its vector programs while it runs. `PS2_VU_RECORD=<folder>` and `PS2_VU0_RECORD=<another>` have `ps2check` keep
   each one it had no translation for, as the unit's code memory under a name of key and entry address. Play the parts that
   matter: `--load-state` starts in the middle.
4. `vurecomp <VU1 folder> generated --vu0-dir <VU0 folder>` translates the recordings. Build again.

`wii/tools/explore.py work/assets/game.elf --disc game.iso --work <folder>` does steps 2 to 4 in a loop: it runs the game
for some frames, collects the addresses it called that the translator had not found, the code it unpacked into memory and the
vector programs it sent, and translates again until a run needs nothing new. `-- --press 400:start` and the like after it go
to `ps2check`; run it again on the same folder to go further in. `--pnach <file>` translates the game with a PCSX2 patch file
(wide screen, 60 pictures a second, fixes) in it, `--pnach-section <name>` with one of its sections; the runner then takes
`--patches patches.txt`.

When a run needs nothing new, `explore.py` tunes the translation for the Wii and repeats the run, which has to leave the same
pictures and memory (`--no-tune` leaves this out):

- It samples where the runs spend their time and lists the busy units in `generated/hot_units.txt`. The Wii's build makes those
  for speed and puts them in MEM1, without being told. The others that ran at all, in `generated/warm_units.txt`, are made for
  speed too and lie in MEM2. The rest is made small: every load and store of the game is a call there. `--busy <percent>` sets how much of the time the units in MEM1 cover (97). The link stops when the program is
  larger than the console's memory: list fewer then.
- It records a run with a `-DPS2_COVER` build, in `cover.txt`. Loads and stores of code that ran and stayed in main memory go
  without the test of their address (`eerecomp --far`). One that leaves it after all faults, and the runner serves it from the
  fault: right, but slow, so record the scenes that matter.
- With `--iopblocks <the program tools/iopblocks builds>` the blocks the I/O processor went through (the sound driver, mostly)
  become C++. The others are interpreted.
- It has the vector flags worked out only where the game reads them, if no recorded VU0 program does. By default they are worked
  out after every sum, and the paired single form of the sums is not used. A program that no run sent is not looked at: play
  the scenes that matter.
- Its vector programs are `vurecomp --fast`. `--exact` keeps the console's arithmetic, for comparing.

What is busy is measured on the PC in the scenes the runs reached, so reach a heavy one: `-- --load-state fight.state`, say, with
`--frames` past the state's own frame (it counts from the game's start). Runs on the same folder add up.

Code a game loads after its boot program (overlays, unpacked images) needs translating too. Where the loop cannot see it
all (the image at the end of a run is the one it keeps), `PS2_CAPTURE_AOT_DIR=<folder>`,
`PS2_CAPTURE_AOT_FRAMES=1200,2400` and `PS2_CAPTURE_AOT_BASES=0x00100000` save main memory from each base (on 16 KB) at those
frames. `eerecomp --aot <folder>` takes such images.

To check a translation: `PS2_VU0_VERIFY=1` runs each VU0 program in the interpreter as well and reports any difference,
`PS2_VU_CHECK=1` does so for one VU1 call in 64, and `PS2_VU0_INTERPRET=1` or `PS2_VU_INTERPRET=1` leaves the translation out.
With `PS2_FAST_FP`, the default, last bits differ. Recordings and captures are the game's code: keep them outside Git.

## On a Wii

    sd:/apps/<title>/boot.dol       ps2wii_loader.dol
    sd:/apps/<title>/program.dol    ps2wii.dol
    sd:/ps2/<title>/                the disc, split into files under 4 GB (tools/ps2_disc.py)

`cmake --build build/wii --target ps2wii_app` makes `app.zip` (`app_<title>.zip` for a title of its own), which holds the
`apps` folder.

`--memcard memcard.ps2` (in `config.txt`) puts a memory card in slot 1, a file in the title's folder that PCSX2 can read too.
It stays in its file, behind a cache of 99 KB; `mcformat.py` makes a formatted one, and a missing file is an unformatted card.
Without the option the slot is empty.

Things to try on a console, where Dolphin shows no difference:

- `--speculate` lets loads run ahead of a branch: 3% off a frame in another of WiiLibs' runtimes, not measured here.
- `--env PS2_GX_TEV_SYNC=0` leaves out the pixel sync that keeps colours right on a console.
- `--env PS2_GX_NORMALS_APART=1` gives lit models' normals an array of their own. xi-on-anything saw wrong colours on a console
  with normals in one row with the places, which is how Tekken 5's characters are drawn; its fights were seen right on one.
- `--env PS2_GX_RULES=1` checks every graphics command against the console's rules and logs what breaks one.

`-DPS2WII_TITLE=<title>` sets the folder's name. The launcher offers sound, frame skipping and diagnostics, and keeps
the choices in `launcher.txt` in the title's folder (`sound`, `every_frame`, `diagnostics` as `key=0|1`). It is moved through
with a GameCube controller, a Wii Remote (sideways, or upright with a Nunchuk) or a Classic Controller. Options in
`config.txt` win over it, and `--no-launcher` or `--net` leaves it out. HOME goes back to the loader's caller. A run that crashes shows a report and writes it to the card.

## Runs on a Wii

Builds can be tried on a Wii over the network with nobody at it. The Wii waits in the receiver (`receiver/`) and comes back to it when a run ends.

1. Build it: `cmake --build <build> --target receiver_app` makes `PS2-Wiiload-Receiver.zip`. Unpack it onto the SD card.
2. Put the game's disc on the card as `sd:/ps2/<title>/`. It is the one thing that is not sent.
3. Start "PS2 Wiiload Receiver" in the Homebrew Channel. It shows the Wii's address, and RESET leaves it.
4. Pair it with your PC once: `WIILOAD=tcp:<address> wiiload <build>/xi-return-test.dol`, then tap RESET on the Wii within 45 seconds when it asks
   whether to trust the PC. The receiver keeps the PC's address on the card and takes programs from no other. The test shows a message and returns to the receiver.
5. Run something:

       wii/tools/wii_net_run.py --wii <address> --title <title> --name try -- --run 600

The program goes to the card once and is sent again only when it has changed. `--file <local>[:<name>]` puts other files there, such as a save state.
`--wait-receiver` only waits until the receiver is ready. Use this on a network you trust: nothing sent is encrypted, and the receiver knows its PC by the address alone.

### Replays

`replay.py` plays a list of scenes one after another and reports the speed of each. A scene is a save state, the controller's state from there on and a
fixed clock, so the game goes the same way each time. A list is a text file:

    * --sound
    fight  --state fight3900.state --frames 600 --moves "60:square 200:lright:40" --mark 200:throw --shot 400
    story  --state story4450.state --frames 600 --pads story.pads

    wii/tools/replay.py run scenes.txt --wii <address> --title <title>
    wii/tools/replay.py run scenes.txt --wii <address> --title <title> --baseline build/replay/<an earlier run>
    wii/tools/replay.py record scenes.txt throw --wii <address> --title <title> --state fight3900.state

`record` lets you play a scene with the controller once and adds it to the list. HOME ends it. Each run leaves the logs, pictures, `report.txt` and `report.json` in
`build/replay/`. The exit status is 0 when all is well, 1 when a scene failed, 2 when nothing could run, and 3 when a phase got slower or a
picture changed against `--baseline`. `--dolphin --sd <folder>` plays the same list in Dolphin. `replay.py --help` has the rest.

## Vector programs no run has sent

A scene that was not played sends programs nobody recorded, and the interpreter that then runs them is the slowest thing in the
runner. `explore.py` looks through the memory its run left for more of them (`tools/vu_static.py`) and translates those too
(`vurecomp --vu1-unseen`), into files the Wii's build makes small and puts in MEM2. They change nothing of a run that does not
send them. What a game loads later than the run went, or keeps packed, is not found: `explore.py` then needs a run that reaches it.

## Vertices on the GPU

A PS2 game moves and lights its vertices on vector unit 1, which is the processor's work here. Where a program does no more
than that, GX does it instead: `tools/vu_strips.py` runs every recorded program as expressions, takes the ways through it
whose strips are a matrix, a division by W, up to three lights, and triangles left out by the GS's range or by their turn, and
writes `generated/vu1_strips.cpp`, which hands GX the vertices as the game stores them (`gs/vu_strips.hpp`). `explore.py` does
this at the end of its tuning and keeps what holds:

- Every strip of the run is held against the packet the program itself makes: places to a quarter of a pixel, depths, colours,
  textures, and which triangles are drawn. The registers GX's way does not set are filled with junk. Memory and pictures have to
  be the same, and a program they change with is left as it is (`strips_left.txt`).
- The run is drawn by GX with and without the strips. At most 2% of a picture's pixels may differ clearly.

What to know:

- GX clips a triangle that reaches out of the GS's range, where a program leaves it out whole. A game's own clipper that looks
  for those finds none, and has nothing to do.
- Left on the processor: bending (below), programs whose vertices do not lie behind a quadword that
  holds their number, strips that are not ST, RGBAQ and XYZF2, and everything a run did not go through.
- GX lights with normals of unit length. Where a game's skinning leaves shorter ones, at a bent joint, the shade is a little
  brighter than the console's.
- Fog is not drawn, as on the way without this.
- A strip whose packet sets the registers the strip before it set does not send them again, while nothing else went to the GS.
- `PS2_NO_VU_STRIPS=1` leaves it out. `vu_strips.py <folder>/vu1 <out.cpp> --list` says of every program why it is left.

GX gives a vertex one matrix and has no sum of several, which a model that bends at its joints needs. A program that bends
vertices in place, each by the matrices of up to four joints and their weights, is recognised too, and done in the processor's
paired singles (`gs/vu_bend.hpp`): the matrices are summed first, and the place and the normal go through the sum. In Dolphin
that takes about 90 cycles for a vertex with up to four joints and a normal. `explore.py` holds every bent vertex of its run
against the program's own. The program that draws them may still leave the rest to GX.

## A title of its own

None is included here; [tekken5-wii](https://github.com/wize-logic/tekken5-wii) has one for Tekken 5. A game that needs more
speed than its translation has gets a folder `games/<name>/` with a `CMakeLists.txt` that calls
`ps2_add_title(<name> GENERATED ... SOURCES ...)` and sources that define `ps2wii::title` (`host/title.hpp`). They can
register vector programs written by hand, read display lists where the DMA tags point, and replace functions of the game:

- `eerecomp --natives <list>` names functions of the game that have host code. A PC build compares them with the
  translation as it runs (`PS2_EE_NATIVE_CHECK=<n>`).
- `eerecomp --held-units <list>` keeps the game's registers in locals of the units a profile found hot.
- `eerecomp --hot-entries <file>` tests for the functions called most before the table every call goes through.
- `eerecomp --cover <file>` and `--far <file>` take what runs of a `-DPS2_COVER` build saw: code that never ran goes to
  MEM2, loads and stores that never left main memory are not tested.
- `vurecomp --fast` makes vector programs that use the host's floats.

None of these change what `eerecomp` does without them.

## Byte order

The PS2 is little-endian and the Wii big-endian. Code for the runtime is right on both when it keeps to this:

- The game's memory stays little-endian on every host: main memory, scratchpad, VU code, the GS's, the IOP's, packets and DMA
  tags. Reads and writes of it go through `ps2::load<T>` and `ps2::store<T>`, `ps2::load128` and `ps2::store128`
  (`ps2/cpu.hpp`), never through a `memcpy` into a number or a cast pointer. Bytes from a disc or a memory card are copied
  as they are.
- Two memories can be in the host's own order: the sound chip's halfwords, and the VUs' data in a build with
  `PS2_VU_MEM_NATIVE` (`vu_load128`). Only their own accessors touch them.
- A `Reg128` holds its bytes back to front there. `r.w[0]` is lane 0 on both; the host's vectors are not, so VU code makes
  them with `vload` and friends.
- A structure in a save state needs a `state_swap` beside it, or the big-endian build does not compile.

`tests/check_ee.sh` runs one program over all of this on both byte orders and compares memory and pictures; a test that
builds the game's memory by hand needs the same care.

## Check the sound without playing

`PS2_AUDIO_HASH=<file>` writes a hash of the sound a line each second, the same on a PC and a Wii for the whole-number
mixer (`PS2_SPU2_FLOAT=0`). `PS2_SPU2_TRACE=<prefix>` with `PS2_SPU2_TRACE_FRAMES=3910-4100` records what a game gave the
sound chip in those frames, and `spu2_replay <file> [<times>]` (a test of `tests/runtime`) runs the chip alone on it, says
whether output, registers and memory are the recorded run's, and how long it took. A recording holds the game's sound: keep
it outside Git.

## Tools

| Tool | What it does |
|---|---|
| `explore.py` | translates a game in rounds: runs it, and what was missing goes into the next translation |
| `pnach.py` | fetches, lists and applies PCSX2 patch files (`explore.py --pnach` uses it) |
| `play.py` | plays a game in `ps2check` in short stretches of scripted buttons, with pictures and a save state after each |
| `autotests.py` | runs the public ps2autotests and compares what they print with what a real PS2 printed |
| `windows.py` | keeps the code a game unpacks while it runs, from a memory dump (`explore.py` uses it) |
| `disc.py`, `mkiso.py` | turn a CD dumped as BIN and CUE into an ISO, list and extract its files; make a small test disc |
| `wii_package.py` | makes the Homebrew Channel app of a title in a zip (the target `ps2wii_app`): your own build, not to be passed on |
| `fma_check.py` | lists the fused multiply-adds in PowerPC objects, for code that must give another machine's bits |
| `mcformat.py` | makes an empty formatted memory card for `--memcard`, or checks one |
| `wavcheck.py` | looks for gaps, clicks and a wrong length in a sound recording (needs NumPy) |
| `ps2_disc.py` | splits a disc image for FAT32, or packs the sectors some runs read |
| `dolphin_run.py` | runs a program in Dolphin without a window and reports its log, pictures and time |
| `wii_net_run.py` | sends a build to a Wii in the Homebrew Channel or the receiver, runs it and brings back its log and files |
| `replay.py` | plays recorded scenes on a Wii or in Dolphin, reports their speed and compares it with an earlier run |
| `wl_profile.py`, `profile_groups.py` | name the functions of a profile (`--profile`) and sum them by part, or write the list of hot units |
| `step_census.py` | names what a stepped frame ran and touched (`--step-census`) |
| `dolphin_hostprof.py`, `qemu_icount.py` | what a run costs Dolphin's host, and how many instructions it takes under QEMU |
| `png_compare.py` | compares frames |
| `vu_strips.py` | writes the code that leaves a vector program's vertices to GX (`explore.py` uses it) |
| `vu_static.py`, `vu_sym.py`, `vudis.py`, `vu_body.py` | find, read and hash vector programs in a disc's code |
| `ppc_islands.py` | assembles the Wii's units with the likely side of a test falling through |

`tools/iopblocks` builds the translator for the I/O processor's hot blocks. `explore.py --iopblocks` uses it. By hand: run `ps2check`
with `PS2_IOP_BLOCK_DUMP=<file>`, then `iopblocks <file> --out <the game's generated folder>`.

## Checks

`tests/check_wii_port.sh` boots the synthetic disc in `ps2check` on this machine and on big-endian PowerPC, and links the Wii
programs. It draws nothing and proves nothing about a game or a Wii.

`wii/tools/autotests.py --work <folder>` runs the 55 programs of the public [ps2autotests](https://github.com/unknownbrackets/ps2autotests)
and compares what they print with what a real PS2 printed. 54 print the same, on a PC and on big-endian PowerPC; `vu-lower-efu`
differs in the last bit of some results. It fetches them from GitHub, so it is not one of the container's checks.

## Weighed and left out

Parts of xi-on-anything's graphics layer that this runtime has no use for, with why:

- Side targets (a small target drawn beside the main one, so that neither is copied out): the main picture of Tekken 5's fights is
  640 wide, all of GX's 640 columns, and its shadows' target 256 by 256. Nothing is free beside it.
- State lists (a draw's registers read back out of the FIFO and called again): they need a caller that knows a draw will
  come again with the same state, as a zone's records do. The GS's stream has no such name, and a PC cannot run or test them.
- Gathered vertices (words of several arrays sent in the vertex itself): what a strip's writer does here already. For the
  lighting they were made for, there is `PS2_GX_NORMALS_APART`.
- A sky's own end of the depth range: the GS's depths are the game's numbers, which later draws are compared with. Moving some
  of them would change who is in front.
