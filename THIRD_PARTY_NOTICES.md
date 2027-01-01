# Third-party notices

This file summarizes third-party code present in the source tree. The applicable license text and notices remain with the relevant files; those terms govern that material and are not replaced by the project license.

The PS2-to-Wii-Recomp contributors license their original work under [MIT](LICENSE). See the [project history](https://github.com/Haisom/PS2-to-Wii-Recomp/graphs/contributors) for individual contributions.

## Bundled source

- Samir Nuri created [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp). Our [Wii adaptations](third_party/ps2-native-recomp/README.md) build on [ps2-native-recomp by exoteric33 and contributors](https://github.com/exoteric33/ps2-native-recomp/tree/cb5c2b671507423ec44ca6cdd18a3a70e9ee193f). Preserve their [MIT notice](third_party/ps2-native-recomp/LICENSE). [Later upstream licensing](https://github.com/exoteric33/ps2-native-recomp/commit/53c42680eff27b6b7251a9844d6e0a7dc0981999) requires a fresh review before importing changes.
- The IPU decoder uses tables adapted from [Play! by Jean-Philip Desjardins](https://github.com/jpd002/Play-). Keep the [BSD-2-Clause notice](third_party/ps2-native-recomp/runtime/src/ipu/NOTICE) with source and applicable binaries.
- The desktop graphics source includes an altered C++ version of [Mark Adler's puff 2.3](https://github.com/madler/zlib/blob/v1.3.1/contrib/puff/puff.h). Keep the [alteration label and zlib notice](third_party/ps2-native-recomp/runtime/src/gs/gpu/gpu.cpp#L1483-L1505) intact. The Wii build excludes that desktop backend.
- [Memory card format notes](third_party/ps2-native-recomp/runtime/src/iop/mcfs.cpp#L6-L16) credit [Ross Ridge's mymc](https://github.com/ps2dev/mymc) and refer to [upstream format checks](https://github.com/exoteric33/ps2-native-recomp/blob/cb5c2b671507423ec44ca6cdd18a3a70e9ee193f/scripts/mcformat.py) and [ps2sdk by PS2DEV contributors](https://github.com/ps2dev/ps2sdk).

## External tools and libraries

- [devkitPPC and libogc](https://github.com/devkitPro/libogc/tree/v3.2.1) come from devkitPro. Michael Wiedenbauer and Dave Murphy credit On-Line Applications Research Corporation and Eric Valette for RTEMS-derived code. See the [libogc terms](licenses/notices/libogc.txt), including the binary notice requirement. Review the exact compiler runtime, C library and math library used by each build.
- [Wiiuse](https://github.com/wiiuse/wiiuse/blob/master/src/wiiuse.c) originated with Michael Laforest. The [libogc version](https://github.com/devkitPro/libogc/tree/v3.2.1/wiiuse) has [specific GPL terms with a section 18 linking exception](licenses/notices/wiiuse.txt). The [WPAD notice](licenses/notices/wpad.txt) names Michael Wiedenbauer, Dave Murphy, Hector Martin and Zarithya. Check the [Bluetooth stack](https://github.com/devkitPro/libogc/tree/v3.2.1/lwbt) and [AESND](https://github.com/devkitPro/libogc/tree/v3.2.1/libaesnd) separately against the link map.
- The [libfat build recipe](https://github.com/devkitPro/pacman-packages/blob/master/libfat/PKGBUILD) combines [libdvm by fincs and devkitPro](https://github.com/devkitPro/libdvm/tree/v2.1.0) and [FatFs by ChaN](https://github.com/devkitPro/fatfs-mod/tree/v0.15.3). The [ZPL-2.1 notice](licenses/notices/libdvm.txt) and [FatFs notice](licenses/notices/fatfs.txt) describe these reference versions. Verify the installed versions before distribution.
- Optional integrations use the [MCP Python SDK by Anthropic, PBC and contributors](https://github.com/modelcontextprotocol/python-sdk/blob/v1.30.0/LICENSE) and can connect to [hAIsom-Agent by Haisom and contributors](https://github.com/Haisom/hAIsom-Agent). These are external to the converter. Check their own licenses and dependencies when packaging them.
- CI uses [Checkout](https://github.com/actions/checkout) and [Dependency Review](https://github.com/actions/dependency-review-action) by GitHub, Inc. and contributors. The PowerPC tests use [GCC](https://gcc.gnu.org/) and [QEMU](https://www.qemu.org/). Private diagnostics can use [Dolphin](https://github.com/dolphin-emu/dolphin). These tools stay outside distributed converter binaries.

The top-level MIT license applies to project-authored material only. It does not grant rights to user-supplied game images, firmware, or other external content. No such content is included in this repository.

Haisom supplied the [project logo](assets/ps2-to-wii.png). The console names and marks belong to their respective owners. Review artwork separately before reuse. The project is independent of Sony Interactive Entertainment and Nintendo.

See the [inventory and release checklist](licenses/README.md) for the automated checks, their limits and how to produce notices.

## Research references for graphics and testing

The sprite clear optimization and its checks use the existing renderer and test fixtures in this repository. The following projects informed the design. No code, game data or test captures were imported from them.

- [WiiLibs by wize-logic](https://github.com/wize-logic/WiiLibs/tree/902a6477ab9fe1c8868fd5ee3a32ba8da8435210/ps2) (MIT with separate upstream notices). The GS fast paths and conformance tests informed the choice to compare complete graphics memory on big-endian PowerPC.
- [tekken5-wii by wize-logic](https://github.com/wize-logic/tekken5-wii/blob/6383bca82b9e188e22d4f3448f0b15a2dbe93633/wii/README.md) (MIT, with upstream credits to Samir Nuri and exoteric33). Its profiling and scripted runs informed the separation of game ticks, display copies and hardware measurements.
- [Burnout 3 Wii port by Shervin Naseri and contributors](https://github.com/shervinemp/burnout3-Wii/tree/4dae6a812d99f58b2b3d69a15a95309b62b6870d/docs) ([GPL-3.0-or-later for original code](https://github.com/shervinemp/burnout3-Wii/blob/4dae6a812d99f58b2b3d69a15a95309b62b6870d/NOTICE)). Its console tests and renderer notes informed the paired measurements and fallback checks.
