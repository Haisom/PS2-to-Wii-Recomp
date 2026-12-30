# Third-party notices

This file summarizes third-party code present in the source tree. The applicable license text and notices remain with the relevant files; those terms govern that material and are not replaced by the project license.

- `third_party/ps2-native-recomp/` contains source from [exoteric33/ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp), pinned in its directory README to commit `cb5c2b671507423ec44ca6cdd18a3a70e9ee193f`. Its MIT license is preserved at `third_party/ps2-native-recomp/LICENSE`.
- The runtime's IPU lookup tables retain the Play! BSD-2-Clause-style notice at `third_party/ps2-native-recomp/runtime/src/ipu/NOTICE`.
- An altered C++ implementation derived from Mark Adler's `puff.c`/`puff.h` retains the upstream distribution notice in `third_party/ps2-native-recomp/runtime/src/gs/gpu/gpu.cpp`.
- devkitPPC and libogc are external build dependencies and are not vendored here. Their own licenses apply to those tools and libraries.
- Optional AI integrations use the [Model Context Protocol Python SDK](https://github.com/modelcontextprotocol/python-sdk) by the MCP contributors and can connect to [hAIsom-Agent](https://github.com/Haisom/hAIsom-Agent) by Haisom and contributors. Both are external dependencies with their own licenses.

The top-level MIT license applies to project-authored material only. It does not grant rights to user-supplied game images, firmware, or other external content. No such content is included in this repository.
