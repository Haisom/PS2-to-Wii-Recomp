# PS2Wii-Recomp

An experimental toolchain for translating PlayStation 2 software into native Wii PowerPC code. The long-term goal is a reusable conversion core for a broad range of PS2 titles, with optional adapters for title-specific loaders, formats, and controls.

**This project is vibe coded.** The maintainer uses AI coding tools to develop and debug the converter. [Contributors](CONTRIBUTING.md) are welcome to write code entirely by hand, use AI assistance, or combine both. We review changes by the same standards and document what has been tested.

New to the project? The [plain-English glossary](GLOSSARY.md) explains the hardware, build commands and results you’ll see here.

The Wii output must execute translated PowerPC code. A PS2 interpreter or emulator is not an accepted conversion path. Dolphin may be used to validate a generated Wii executable as a Wii target; it is not part of conversion.

## Status

**Research preview.** The converter has produced a native Wii diagnostic from a user-supplied PS2 disc image. The diagnostic has run translated PowerPC code and returned from dynamically loaded native code. **No game is playable yet.** See the [compatibility report](COMPATIBILITY.md) for the evidence and limitations.

- The frontend can inspect raw-sector ISO-9660 images, find the boot ELF through `SYSTEM.CNF`, validate supported PS2 ELF headers, and extract common ELF/XFF/IRX runtime-file candidates.
- Host-side tools can inspect and relocate supported IRX modules, translate reachable EE and IOP instructions into generated C++, and compile generated units for Wii PowerPC.
- A Wii input bridge exposes prototypes for IR aiming, MotionPlus gyro data, Nunchuk, Classic Controller, GameCube controllers, Balance Board, and Zapper-style trigger input.
- A native Wii runner and portions of the runtime are in development. Dynamic code discovery, required PS2 services, graphics, audio, storage, and accessory behavior are incomplete.
- A private 512×448 source capture from the Wii runner shows a readable memory-card prompt. An interactive gameplay loop and working gameplay controls remain unverified.

Compatibility is not claimed for any complete game today. Unsupported formats and instructions should be reported clearly. Future compatibility work should stay in the shared core where possible and use optional per-title adapters only where needed.

## Build and use

The command-line frontend requires Python 3.10 or later. The host recompiler requires a C++20 compiler and CMake. Wii PowerPC objects require devkitPPC and libogc.

### Building a native diagnostic on Windows

Build the host recompiler as described in the [handoff](PROJECT_HANDOFF.md#reproduce-a-diagnostic-build). Use a new private output path without spaces, outside any Git checkout. The input ISO can have spaces.

~~~powershell
python ps2wii.py build-diagnostic "D:\authorized-input\disc.iso" --recompiler D:\work\host\eerecomp.exe --devkitpro C:\devkitPro --output D:\work\diagnostic --jobs 4
~~~

The command extracts the boot ELF and candidate modules, translates EE and IOP code, compiles PowerPC objects, plans code banks and invokes the strict Wii build. Check `build-state.json` and the individual step logs. Use `--runtime-bin` if the host recompiler needs a DLL directory. This path currently requires discoverable IRX modules. It cannot automatically supply proprietary loaders, missing VU programs or unsupported services.

If the command succeeds, use the output's `wii-build` subfolder with the probe below. The command never launches Dolphin, publishes anything or marks a title playable.

Both `build-diagnostic` and `translate-game` accept `--ee-unit-kib 4`, `8` or `16`. The default remains 16 KiB of PS2 address space per translated unit. Smaller units are experimental. They can reduce the amount of unused code loaded alongside frequently called functions, but add calls across unit boundaries. Rebuild the host recompiler before using the smaller sizes. Use a new output directory and collect new placement profiles after changing the unit size. The separate `--units-per-chunk` setting groups compiled units into loadable blocks.

### Individual conversion stages

```powershell
python .\ps2wii.py inspect "D:\authorized-input\disc.iso"
python .\ps2wii.py extract-candidates "D:\authorized-input\disc.iso" --output "D:\work\runtime-inputs"
python .\tools\ioprecomp\inspect_irx.py "D:\work\runtime-inputs"
```

For supported IRX modules, link the candidates together and generate native IOP source from the linked image. The linker records relocated entry points and code pointers in the same folder. Pass the **folder** to preserve those roots and module placements.

~~~powershell
python .\tools\ioprecomp\link_irx.py "D:\work\runtime-inputs\runtime-candidates" --output "D:\work\linked"
python .\tools\ioprecomp\ioprecomp.py --strict-aot "D:\work\linked" "D:\work\iop-generated"
~~~

See [PROJECT_HANDOFF.md](PROJECT_HANDOFF.md) for the additional inputs required to link a diagnostic DOL. [COMPATIBILITY.md](COMPATIBILITY.md) records the scope of each test. All outputs belong outside the source checkout.

### Testing a generated Wii diagnostic

Use an empty **new path** for a disposable 4 GiB card. The ISO and native package must fit together. This tool never accepts a physical SD device as the destination. Keep the private workspace on a volume with space for the card and logs. Use the same authorized source for the build and ISO.

~~~powershell
python -m tools.wii_probe init D:\work\probe D:\authorized-input\disc.iso
python -m tools.wii_probe stage D:\work\probe D:\work\wii-build
python -m tools.wii_probe run D:\work\probe D:\work\wii-build --dolphin D:\Dolphin\Dolphin.exe --seconds 90
python -m tools.wii_probe inspect D:\work\probe --summary --output D:\work\run-01
~~~

Initialize once. Each **stage resets the scratch filesystem and discards previous traces and recordings**. Export them first to a new private folder. Staging checks overlay sizes and CRCs, reads back each new file by SHA-256, and reuses the verified disc extent. Add `--verify-disc` to recheck it. The optional run command opens only the generated Wii DOL with a temporary profile, disables folder sync and stop prompts, and closes its own process at the time limit. A timeout or a runner boot marker alone cannot establish a successful conversion.

Use `python -m tools.wii_probe compare-loads D:\work\run-01 D:\work\run-02` to compare two different bank placements for the same diagnostic executable. It reports cumulative code loads and bytes at matching guest checkpoints. See [the handoff](PROJECT_HANDOFF.md#reading-a-diagnostic-trace) for the comparison requirements.

Add `--input-profile PATH` to the stage command to select [per-title Wii controls](wii-input/README.md#per-title-controls). Profile selection, sensor observations and verified gameplay are separate checks.

For reproducible private diagnostics, [schedule a button press](PROJECT_HANDOFF.md#checking-a-menu-with-diagnostic-inputs) on a disposable card. Synthetic input can trigger real menu actions. No presses are scheduled by default.

The report separates a display request from a successful copy to the Wii framebuffer. A single-color image still counts as a copy. Diagnostic builds attempt to save the first source image with different RGB values as `first.bmp`. Add `--picture-interval 18` to the stage command to [capture later pictures](PROJECT_HANDOFF.md#graphics-completion-and-private-pictures). Check them visually before drawing conclusions about rendering. Keep images, execution traces, recordings and build outputs private. See the [build handoff](PROJECT_HANDOFF.md) for using a matching report to guide code placement.

Only use software and files you are authorized to examine. This repository contains no game images, BIOS, NAND, extracted game data, or generated game-specific binaries. Keep those files and all conversion outputs outside the repository.

## Translating the converter

The main command's help, progress and status messages use a flat UTF-8 JSON catalog. The English text is the key. Keep keys intact and translate values using a text editor or a service such as Crowdin or Weblate configured for flat JSON. Exchange only the catalog. No service credentials, game data or network access are required by the converter.

~~~powershell
python -m tools.localize export D:\work\en.json
# After downloading a translated file from the community project
python -m tools.localize build D:\work\translated.json D:\work\ui.json
if ($LASTEXITCODE) { throw "Catalog validation failed" }
$env:PS2WII_CATALOG = "D:\work\ui.json"
python ps2wii.py inspect --help
~~~

Preserve named fields and formatting such as `{address:#010x}`. Fields can change order. Blank or absent values use English. Invalid fields, repeated keys, outdated keys, control characters and percent expansion fail validation before replacement. A build can run this step again after receiving a new catalog. Each new invocation reads the selected file. Remove the environment variable to use English.

This workflow leaves command syntax, machine-readable reports and game content unchanged. Detailed technical errors, Python's built-in argument labels and separate utilities may still appear in English. There is no mid-command reload or automatic connection to a translation service.

## Development

See [CONTRIBUTING.md](CONTRIBUTING.md) for contribution expectations and [ROADMAP.md](ROADMAP.md) for milestones and evidence. Project-authored code is MIT licensed; see [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for the treatment of included third-party code and notices.

## References

- [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) — vendored runtime and compiler source, with local Wii portability changes documented in its directory README.
- [PS2Recomp](https://github.com/ran-j/PS2Recomp) — recompiler research reference.
- [devkitPro libogc](https://github.com/devkitPro/libogc) — Wii runtime and input APIs.
- [Dolphin](https://github.com/dolphin-emu/dolphin) — optional Wii-target executable validation only.

For agent continuity, [AI_CONTEXT.md](AI_CONTEXT.md) is the authoritative project status and handoff record.
