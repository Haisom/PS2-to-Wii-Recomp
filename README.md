<p align="center">
  <img src="assets/ps2-to-wii.png" width="288" alt="PS2 to Wii logo with code brackets and a gear">
</p>

# PS2-to-Wii-Recomp

An experimental toolchain for recompiling PlayStation 2 software into native Wii PowerPC code. **No game has reached verified gameplay.**

**[Project wiki](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki)** · [Current status](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Current-Status) · [Roadmap](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Roadmap) · [Getting started](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Getting-Started) · [Glossary](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Glossary)

## What you can test

The public source includes the converter, runtime components, and [synthetic tests](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Getting-Started) you can run without a game. Local development builds have drawn recognizable startup screens in Dolphin. Reproducing those runs requires additional development code and authorized game data. No ready-to-play Wii game is included.

Use your own authorized inputs. Keep game files, firmware, extracted data, generated game code, binaries, saves, captures and private logs outside Git. The conversion path must use compiled PowerPC code. Dolphin is optional for testing generated Wii executables.

## How we develop the project

The maintainer sets the goals and directs the work. AI agents often write and revise code, run tests, and investigate failures. They can also open or merge pull requests when the maintainer authorizes it. We call this workflow **vibe coded**.

We welcome [fully human-written and AI-assisted contributions](CONTRIBUTING.md). GitHub [checks the converter and runtime](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/Contributing#synthetic-verification) with synthetic inputs. Gameplay and physical Wii testing require separate evidence. A pull request can merge without independent human approval.

The toolchain builds on [exoteric33’s PS2 native recompiler](https://github.com/exoteric33/ps2-native-recomp). See [third-party notices](THIRD_PARTY_NOTICES.md) for upstream authors and licenses.

## Optional AI integrations

The converter, tests, and generated Wii programs run without an AI model. The [optional prompt interface](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/AI-Integrations) lets developers connect a local agent or a client such as Codex or Claude Code. Local mode works without an account and never switches to a cloud model automatically.

## Support the project

You can [support development on Patreon](https://www.patreon.com/c/PS2toWiiRecomp) or [contribute code, tests, and documentation](CONTRIBUTING.md).

---

[MIT license](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md) · [License checks](licenses/README.md) · [Research references](https://github.com/Haisom/PS2-to-Wii-Recomp/wiki/References)
