# The receiver

`xi-receiver` of [XI on Anything](https://github.com/wize-logic/xi-on-anything) at `139d21c054653c669138abb6e71e096a87fe7c75`, [MIT](../../licenses/notices/xi-on-anything.txt). Its code is
what it is there, because that is what was tried on a real Wii. Only the name it shows is ours, "PS2 Wiiload Receiver": a line of `loader/loader.c` and the
texts of `loader/meta.xml`. Every other file but this one is byte for byte the same. Change the code there and copy it. The app's folder has to stay `apps/xi-receiver`.

| Here | There |
|---|---|
| `loader/`, `launcher/`, `*.h`, `exit_wii.c` | `platforms/wii/` |
| `plat.h` | `runtime/portable/plat.h` |
| `tests/` | `tests/wii/` |

`wii/CMakeLists.txt` builds it with that project's own flags (target `receiver_app`). One part is ours: its correction of libfat's cache
(`dvm_cache_fix.c`, ZPL-2.1) is not copied. `wl/platform/wii/sd_cache_split.c` stands in for it, as in this project's other programs.

The rest of the project meets it in two places. The programs it starts leave its copy in MEM2 alone (`wl/platform/return_area.h`), and
`tools/wii_net_run.py` sends it this project's loader, which fetches the large program. [How to use it](../README.md#runs-on-a-wii).
