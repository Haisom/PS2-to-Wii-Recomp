# Third-party notices

This file summarizes third-party code present in the source tree. The applicable license text and notices remain with the relevant files; those terms govern that material and are not replaced by the project license.

- `third_party/ps2-native-recomp/` contains source from [exoteric33/ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp), pinned in its directory README to commit `cb5c2b671507423ec44ca6cdd18a3a70e9ee193f`. Its MIT license is preserved at `third_party/ps2-native-recomp/LICENSE`.
- `third_party/ps2-native-recomp/` also contains the Wii work of [wize-logic/tekken5-wii](https://github.com/wize-logic/tekken5-wii) (MIT, with upstream credits to Samir Nuri and exoteric33), merged at the commit its directory README names.
- `tests/runtime/` contains disc-free tests of ps2-native-recomp by Samir Nuri, exoteric33 and contributors (MIT), as tekken5-wii carries them, changed to run on big-endian hosts too.
- The row-wise paths of `third_party/ps2-native-recomp/runtime/src/gs/raster.cpp`, the sound chip's recorder (`runtime/src/iop/spu2_trace.hpp`), `tests/ee/`, `tests/modules/` and `tests/tools/` come from [WiiLibs](https://github.com/wize-logic/WiiLibs) by wize-logic too (MIT); `tests/modules/greatest/` is Scott Vokes's test framework (ISC, its license beside it).
- `wii/wl/` contains modules of [WiiLibs](https://github.com/wize-logic/WiiLibs) by wize-logic. Its MIT license is preserved at `wii/wl/LICENSE`.
- `wii/wl/platform/wii/dvm_cache_fix.c` is the disc cache of [libdvm](https://github.com/devkitPro/libdvm) 2.1.0, copyright fincs and devkitPro, with a fix by wize-logic made in [xi-on-anything](https://github.com/ff-on-anything/xi-on-anything). Its Zope Public License 2.1 is preserved beside it as `LICENSE.libdvm`.
- The runtime's IPU lookup tables retain the Play! BSD-2-Clause-style notice at `third_party/ps2-native-recomp/runtime/src/ipu/NOTICE`.
- An altered C++ implementation derived from Mark Adler's `puff.c`/`puff.h` retains the upstream distribution notice in `third_party/ps2-native-recomp/runtime/src/gs/gpu/gpu.cpp`.
- devkitPPC and libogc are external build dependencies and are not vendored here. Their own licenses apply to those tools and libraries.
- `docker/Dockerfile` copies devkitPPC, libogc and their license texts from devkitPro's published image into a locally built one. No image is distributed here.
- Optional AI integrations use the [Model Context Protocol Python SDK](https://github.com/modelcontextprotocol/python-sdk) by the MCP contributors and can connect to [hAIsom-Agent](https://github.com/Haisom/hAIsom-Agent) by Haisom and contributors. Both are external dependencies with their own licenses.

The top-level MIT license applies to project-authored material only. It does not grant rights to user-supplied game images, firmware, or other external content. No such content is included in this repository.

## Research references for graphics and testing

The sprite clear optimization and its checks use the existing renderer and test fixtures in this repository. The following projects informed the design. No game data or test captures were imported from them.

- [WiiLibs by wize-logic](https://github.com/wize-logic/WiiLibs/tree/902a6477ab9fe1c8868fd5ee3a32ba8da8435210/ps2) (MIT with separate upstream notices). Its GS fast paths and conformance tests first informed the choice to compare complete graphics memory on big-endian PowerPC; both have since been brought over (above).
- [tekken5-wii by wize-logic](https://github.com/wize-logic/tekken5-wii/blob/6383bca82b9e188e22d4f3448f0b15a2dbe93633/wii/README.md) (MIT, with upstream credits to Samir Nuri and exoteric33). Its profiling and scripted runs informed the separation of game ticks, display copies and hardware measurements.
- [Burnout 3 Wii port by Shervin Naseri and contributors](https://github.com/shervinemp/burnout3-Wii/tree/4dae6a812d99f58b2b3d69a15a95309b62b6870d/docs) ([GPL-3.0-or-later for original code](https://github.com/shervinemp/burnout3-Wii/blob/4dae6a812d99f58b2b3d69a15a95309b62b6870d/NOTICE)). Its console tests and renderer notes informed the paired measurements and fallback checks.
