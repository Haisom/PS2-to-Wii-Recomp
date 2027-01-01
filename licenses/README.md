# License checks and release checklist

The [MIT license](../LICENSE) covers original project contributions. The [credits](../THIRD_PARTY_NOTICES.md) distinguish bundled work, independently installed tools, linked libraries and research references. The [inventory](inventory.json) records reviewed notice text, source links, authors, the artwork fingerprint and dependency declarations.

## Before submitting a change

1. Stage the files you intend to submit. Check `git diff --cached` for private content and unexpected dependencies. Run the following commands at the repository root using Python 3.10 or newer and Git.

   ```sh
   python3 -B tools/check_licenses.py
   python3 -B -m unittest discover -s tests -p 'license_policy.py' -v
   ```

2. For a new import or adaptation, provide the source URL, immutable revision, copyright holders, applicable license, affected files and modifications in the PR. Check file-specific terms, including in generated templates and headers. Preserve the original notices and update the credits and inventory together. Explain research-only references separately. If permission is uncertain, leave the material out pending review.
3. For `third_party/` changes, compare the patch with the cited revision and identify local edits. Confirm the provenance of each change before accepting the candidate `vendor_sha256` printed by the check. This fingerprint covers sorted tracked paths and file contents with CRLF normalized to LF. The base pin stays at [cb5c2b67](https://github.com/exoteric33/ps2-native-recomp/tree/cb5c2b671507423ec44ca6cdd18a3a70e9ee193f) until a deliberate rebase. Keep later backports individually credited. The [upstream license change](https://github.com/exoteric33/ps2-native-recomp/commit/53c42680eff27b6b7251a9844d6e0a7dc0981999) makes a current-branch copy unsafe to assume MIT.
4. For a dependency or license change, review the upstream terms and the intended use before adjusting the policy or hashes. Record the reason for an exception. Have another contributor inspect changes to the checker, workflows and inventory when possible. Never refresh hashes just to clear a failure.

## What GitHub checks

The required **Disc intake and converter pipeline** job runs the offline checks and builds a reference notice file on pull requests and pushes to main. The same workflow can be run manually. The checker reads tracked working files, including unstaged edits to tracked paths. It checks the project and upstream MIT texts, embedded and standalone notices, author names, vendored snapshot, logo, common manifest names, MCP pins, Wii library flags and Action references. It rejects unknown binary content containing NUL bytes, several private formats and paths matching the repository's ignore rules.

On pull requests, [GitHub Dependency Review](https://github.com/actions/dependency-review-action) also compares licenses for changes visible to GitHub's dependency graph. Separate lists apply to source imports and external dependencies. A blocked license calls for review of that use. GitHub may lack metadata for packages, transitive dependencies or native libraries. Review those explicitly. Neither check can identify every unmarked copy, evaluate trademark rights or prove ownership.

## Before distributing binaries

- [ ] Build from a reviewed commit. Inspect the actual link map, bundled files, generated helpers and runtime templates. Record exact toolchain and library versions, modifications and source URLs. Check compiler runtime exceptions, newlib, Bluetooth, audio and any additional components selected by the linker.
- [ ] Run `python3 -B tools/check_licenses.py --bundle ../THIRD_PARTY_NOTICES.txt` with a **new** output path outside the checkout. It combines the project and third-party notices including reference Wii SDK texts. The reference versions are libogc 3.2.1, libdvm 2.1.0 and fatfs-mod 0.15.3. Compare them with the installed sources. Replace mismatched notices, add missing ones and indicate which components actually ship.
- [ ] Preserve MIT notices and include applicable BSD and ZPL terms and disclaimers in the distribution. For Wiiuse read the [libogc-specific section 18](notices/wiiuse.txt#L624-L640). Verify that linked modules qualify as independent and that any modified version retains the exception. Check source delivery obligations for the library itself. Preserve any required modification notices and dates.
- [ ] Supply corresponding source or other required materials where applicable. Keep game images, firmware, game-derived code, saves and private test outputs off GitHub and out of release packages. Deliver the reviewed notice file alongside the software. Keep a record of the final file list and approvals.
- [ ] Review the logo and other artwork separately for permission and trademark use. The recorded logo hash detects changes only. Avoid any suggestion of endorsement by console manufacturers.
- [ ] Hold the release if the rights or obligations for any included component remain unresolved. A passing CI run alone cannot clear a release.
