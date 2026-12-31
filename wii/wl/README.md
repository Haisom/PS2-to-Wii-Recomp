# WiiLibs modules

Copied from [WiiLibs](https://github.com/wize-logic/WiiLibs) by wize-logic (MIT, `LICENSE`), as
[tekken5-wii](https://github.com/wize-logic/tekken5-wii) carries them. Headers are included as `"wl/<module>/<file>.h"`.

| Module | What it does |
|---|---|
| `base` | result codes, logging, endian readers, hashes, UTF-8 |
| `codec` | GX texture formats and DSP-ADPCM |
| `platform` | the console's GX, video, audio, files, input, threads and memory over libogc, with a host backend |
| `gxsoft` | GX drawn in software, so that what is sent to GX can be looked at without a Wii |

Each module builds for the PC (`host`), for big-endian PowerPC Linux (`ppc-be`) and for the Wii (`wii`).
