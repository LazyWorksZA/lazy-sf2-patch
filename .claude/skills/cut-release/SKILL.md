---
name: cut-release
description: Cut a Lazy SF2 Patch release or pre-release - verify the release branch, live-test the MSI install, upgrade and uninstall, date the changelog, merge and tag only with the owner's OK (final) or dispatch the Release workflow (pre-release), then watch it and clean up. Use when preparing or publishing a vX.Y.Z release or an alpha, beta or rc.
---

# Cut a release

Never merge to `master`, tag or push without the owner's explicit OK for that step (AGENTS.md). Do not open pull requests.

## Pre-releases (alpha, beta, rc)

A pre-release is started by hand, never by pushing a tag. Pushing `vX.Y.Z-alpha.N` fails on purpose, so the run number is the only numbering.

- **Start it** (owner's OK first): Actions, Release, Run workflow (inputs `base` = `X.Y.0`, `stage` = alpha, beta or rc, from the branch to build), or
  ```powershell
  gh workflow run Release -f base=1.2.0 -f stage=alpha --ref master
  ```
- **Version** is `<base>-<stage>.<run number>`, for example `1.2.0-alpha.12`. The workflow builds that commit, then creates and pushes the tag `v<version>` on it (a push by `GITHUB_TOKEN` starts no second run) and publishes a GitHub pre-release, never "Latest".
- **MSI number.** The MSI's internal ProductVersion is hidden from players (Apps shows the Velopack version) but Windows Installer needs it to sort: a pre-release of `X.Y.0` gets `X.(Y-1).(block+run number)`, with block 10000 for alpha, 20000 for beta and 30000 for rc (runs below 10000), so alpha < beta < rc whatever the run numbers, and every pre-release is newer than any `X.(Y-1).z` release and older than the final `X.Y.0`. Bases with Y = 0 or Z > 0 fail with a message. The workflow passes it as `build-installer.ps1 -MsiVersion`. Final releases pass none (it stays X.Y.Z.0).
- **Changelog heading.** All pre-release changes of a version go under one heading, `## X.Y.Z-<stage>` (for example `## 1.2.0-alpha`, no number, no date). The workflow takes a pre-release's notes from it, and a final release's from `## X.Y.Z (date)`. The match is on the whole version token, so `1.2.0` never finds `1.2.0-alpha`. When the final release is cut, fold the pre-release headings into `## X.Y.Z (YYYY-MM-DD)`.
- **Older lines.** Patches for an earlier version come from its `release-X.Y` branch by final tag push (for example `v1.1.4` on `release-1.1`), as in step 5 below.

## Checklist

1. **Release branch.** Branch `release-X.Y` off `master`; merge every feature branch into it. Each branch was reviewed first (`review-task`). `git status` is clean, no game files staged.
2. **CHANGELOG.md.** Rename `## Unreleased` to `## X.Y.Z (YYYY-MM-DD)` (the workflow extracts the release notes by that heading; pre-releases use `## X.Y.Z-stage`, see above), and add a fresh empty `## Unreleased` above it. Check every user-visible change is listed.
3. **Build and tests.** `.\installer\build-installer.ps1 -Version X.Y.Z -Clean` with no warnings, then `build\Release\tools\lazysf2-net-tests.exe` and `dotnet test installer\LazyWorks.SF2Patch.Manager.Tests`.
4. **Live install test** (follow `live-test` rules; the owner must be present, because the MSI is per machine and needs UAC):
   - Install the previous published MSI (`gh release download vPREV --pattern '*.msi'`), start the game once, quit.
   - Install the new MSI over it (upgrade). Check `lazysf2.log` shows the new build with its hooks installed, and `lazysf2.manifest.txt` is right.
   - Uninstall from Windows Apps. The game folder must be back to stock: hash-compare against the game backup. Only files in the manifest may be gone.
5. **Owner OK**, then merge into `master`, tag `vX.Y.Z` (must match `^\d+\.\d+\.\d+$`; a tag with a stage suffix is refused) and push both:
   ```powershell
   git switch master; git merge --no-ff release-X.Y; git tag vX.Y.Z; git push origin master vX.Y.Z
   ```
6. **Watch the Release workflow** (it builds from scratch, attests, creates the release):
   ```powershell
   gh run list --workflow Release --limit 1
   gh run watch <run-id> --exit-status
   ```
7. **Verify the release.** `gh release view vX.Y.Z` must list `Lazy-SF2-Patch-X.Y.Z.msi`, `Lazy-SF2-Patch-X.Y.Z-Setup.exe`, `winmm.dll` and `SHA256SUMS.txt`, with the changelog notes. Spot-check one file with `gh attestation verify <file> --repo <owner>/<repo>`.
8. **Clean up.** Delete merged branches (local and remote) and their worktrees (`git worktree remove`, `git branch -d`). Merge the matching `lazy-sf2-recon` branches there (same flow, owner's OK). Stop any agents whose work landed.

## Report

Version, tag, workflow run result, asset list, what was tested live (and what was not), branches removed.
