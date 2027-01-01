# Contributing

Contributions to the converter software are welcome. Start with a focused issue or pull request describing the code path, format, or Wii service being changed and the evidence used to check it.

We welcome fully human-written code, AI-assisted work, and changes drafted by AI agents. Using AI is optional. **Vibe coded** describes how the maintainer works with agents. It says nothing about who wrote any particular contribution.

Review the changes you submit, credit the original authors and sources, and explain what you tested and what remains unverified. Distinguish automated checks and AI review from independent human review. A merged pull request can pass the required checks without a separate human approval.

The [glossary](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Glossary) explains our terminology. When introducing a term in public documentation, add a short definition using the spelling people will see in the tool or report.

## Project rules

- Keep the shared converter reusable. Put confirmed title-specific behavior in explicit adapters or profiles.
- The final game execution path must use translated Wii PowerPC code. Do not add a PS2 interpreter or emulator as a conversion fallback.
- Do not commit game images, BIOS, NAND, extracted game data, generated game-specific C++ or binaries, save files, screenshots, or logs containing proprietary data.
- Keep user-provided inputs and conversion outputs outside the repository.
- Preserve third-party notices and identify new dependencies and their licenses.
- For copied or adapted work, cite the original authors, exact source revision, license and affected files. Describe what changed. Identify research references separately. Disclose uncertain origins, including agent-suggested code, before requesting a merge.
- Follow the [license and distribution checklist](licenses/README.md) for imports, dependencies, artwork or package changes. Run `python3 -B tools/check_licenses.py` after staging new files.
- Distinguish static translation, successful compilation, Wii-target boot, and playable conversion. Report exactly what was checked.
- Do not claim graphics or frame-rate improvements without measurements.
- Converter interface text must be localizable. Do not place translations or game-provided text in conversion inputs or generated game data.


## Development container

[`docker/Dockerfile`](docker/Dockerfile) holds every tool the project needs: a C++20 compiler, CMake, Ninja, Python, the big-endian PowerPC Linux compiler with QEMU, and devkitPPC with libogc. It works the same on Linux, macOS and Windows (WSL 2), and nothing else has to be installed. Build it once from the top of the repository:

```bash
docker build -t ps2wii-dev docker
```

Run every public check, including a link of a synthetic Wii program:

```bash
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" ps2wii-dev
```

Open a shell with the tools:

```bash
docker run --rm -it --user "$(id -u):$(id -g)" -v "$PWD:/work" ps2wii-dev bash
```

The image contains no project sources, game data or firmware. To convert a disc you own, mount its folder read-only and a private output folder outside the repository, for example `-v /path/to/discs:/discs:ro -v /path/to/private:/private`.

## Changes and checks

See the [contribution guide](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Contributing) for synthetic checks, private diagnostics and reporting standards. Update the [wiki](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki) when behavior changes.

By submitting a contribution, you agree that your original project changes may be distributed under the MIT License in the repository. Existing third-party material remains under its own license.
