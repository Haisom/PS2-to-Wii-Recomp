# PS2 native runtime headers

This directory contains `runtime/include/ps2`, `runtime/src`, and `recomp`
sources from
[`exoteric33/ps2-native-recomp`](https://github.com/exoteric33/ps2-native-recomp),
upstream commit `cb5c2b671507423ec44ca6cdd18a3a70e9ee193f`. The upstream MIT
license is included in `LICENSE`. The source is vendored so the Wii runtime
build can be made reproducible without the separate reference checkout.

The Wii work of [`wize-logic/tekken5-wii`](https://github.com/wize-logic/tekken5-wii)
(MIT) at commit `c673487ea1abc2846e909aafa93a07dba663ebe6` is merged in by a three-way merge against their common
upstream ancestor, `9523732`. It brings:

- one byte-order layer (`runtime/include/ps2/cpu.hpp`): guest memory stays
  little-endian, a register holds its bytes reversed on a big-endian host, so a lane
  is a plain load and only memory accesses swap;
- loads and stores in place in the translated code (`unit_memory.hpp`), registers and
  cycles kept in locals (`eerecomp --held-units`), entry tables of a bit an instruction;
- scalar and paired single forms of the vector operations for processors without a
  vector unit (`vu.hpp`), and VU programs in the host's floats (`vurecomp --fast`),
  whose vector registers are read only once one is needed, and programs no run sent in files of their own
  (`--vu1-unseen`);
- functions of a game replaced by host code (`ee_native.hpp`, `eerecomp --natives`);
- display lists read where the DMA tags point (`dmac.hpp`, `vif.hpp`), interfaces for a
  GS backend that transforms and lights vertices itself (`gs/gpu/gpu.hpp`).

Also changed here, each credited in [the notices](../../THIRD_PARTY_NOTICES.md): the software GS's row-wise paths
(`runtime/src/gs/raster.cpp`) and the sound chip's recorder (`runtime/src/iop/spu2_trace.hpp`) from WiiLibs, and the exact
square roots (`runtime/include/ps2/root.hpp`) from xi-on-anything.

Where both sides had changed the same code, the byte-order layer above is used and the
newer upstream behavior is kept. Translating code while a game runs on a desktop is not
kept up here: builds define `PS2_NO_LIVE` or `PS2WII_STATIC_ONLY`.

The Wii build uses selected runtime sources and the local runner. It requires
`PS2WII_STRICT_AOT` in addition to `PS2WII_STATIC_ONLY`. The strict dispatch
paths stop when required native code is unavailable. The desktop interpreter,
WebGPU renderer and dynamic host compiler are excluded from this conversion
path. Upstream comments describe upstream experiments and do not establish
title support on Wii. See the [compatibility report](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Compatibility)
for verified Wii results.

The Wii port also decodes DMA tags, VIF commands, GIF packet lengths, register
payloads and selected image uploads in guest byte order. Keep forwarded packet
bytes unchanged. Convert scalar fields at the point of use. Preserve guest
byte order in GS memory so wider pixel uploads and narrower indexed texture
reads see the same bytes. The strict Wii
diagnostic can record private EE snapshots and graphics completion counters.
These changes do not establish full vector processor or graphics compatibility.
