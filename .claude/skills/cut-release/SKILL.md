---
name: cut-release
description: Cut a Lazy SF2 Patch release or pre-release - verify the release branch, live-test the MSI install, upgrade and uninstall, date the changelog, merge and tag only with the owner's OK (final) or dispatch the Release workflow (pre-release), then watch it and clean up. Use when preparing or publishing a vX.Y.Z release or an alpha, beta or rc.
---

# Cut a release

Never merge to `master`, tag or push without the owner's explicit OK for that step (AGENTS.md). Do not open pull requests.

## Branches

- **`master`** is the latest production release, plus any patch-release fixes. It never holds pre-release work.
- **`release-X.Y`** collects the next version. Its feature branches are merged into it, and its pre-releases are built from it. A final `X.Y.0` merges it into `master`.
- **A patch release** (`X.Y.Z`, Z > 0) is cut from `master` after a fix branch is merged into it. The same fix is merged into the open `release-X.Y` too.

## Pre-releases (alpha, beta, rc)

A pre-release is started by hand, never by pushing a tag. Pushing `vX.Y.Z-alpha.N` fails on purpose, so the run number is the only numbering.

- **Start it** (owner's OK first): Actions, Release, Run workflow (inputs `base` = `X.Y.0`, `stage` = alpha, beta or rc, from `release-X.Y`, never `master`), or
  ```powershell
  gh workflow run Release -f base=1.3.0 -f stage=alpha --ref release-1.3
  ```
- **Version** is `<base>-<stage>.<run number>`, for example `1.3.0-alpha.12`. The workflow builds that commit, then creates and pushes the tag `v<version>` on it (a push by `GITHUB_TOKEN` starts no second run) and publishes a GitHub pre-release, never "Latest".
- **MSI number.** The MSI's internal ProductVersion is hidden from players (Apps shows the Velopack version) but Windows Installer needs it to sort: a pre-release of `X.Y.0` gets `X.(Y-1).(block+run number)`, with block 10000 for alpha, 20000 for beta and 30000 for rc (runs below 10000), so alpha < beta < rc whatever the run numbers, and every pre-release is newer than any `X.(Y-1).z` release and older than the final `X.Y.0`. Bases with Y = 0 or Z > 0 fail with a message. The workflow passes it as `build-installer.ps1 -MsiVersion`. Final releases pass none (it stays X.Y.Z.0).
- **Changelog heading.** All pre-release changes of a version go under one heading, `## X.Y.Z-<stage>` (for example `## 1.3.0-alpha`, no number, no date). The workflow takes a pre-release's notes from it, and a final release's from `## X.Y.Z (date)`. The match is on the whole version token, so `1.3.0` never finds `1.3.0-alpha`. The workflow stops before the build when that heading has no entries or `## Unreleased` still has some; `.\tools\release_notes.ps1 -Key X.Y.Z-stage` shows the notes beforehand. When the final release is cut, fold the pre-release headings into `## X.Y.Z (YYYY-MM-DD)`.
- **Patch releases** of the production version come from `master` by final tag push (for example `v1.1.4`), as in step 5 below.

### Alpha checklist

1. The work is on its own branch off `release-X.Y`, reviewed (`review-task`), and its entries are under `## X.Y.Z-alpha` (Player features, Fixed or Known issues). A protocol bump is named in its entry ("**Protocol version N:** every PC in a session needs this build").
2. `.\tools\release_notes.ps1 -Key X.Y.Z-alpha` prints the notes. A protocol bump also changes the tests that pin `kVersion`.
3. With the owner's OK: `tools\land.ps1 -Into release-X.Y -MessageFile <file>` from the branch's worktree, then `gh workflow run Release -f base=X.Y.0 -f stage=alpha --ref release-X.Y`.
4. `gh run watch <id> --exit-status`, then `gh release view vX.Y.0-alpha.N`: the MSI, Setup.exe, the Manual zip, the Tacview add-on zip and `SHA256SUMS.txt`, with the alpha notes.
5. A fix that also concerns the production version goes to `master` as well (patch release), from a branch off `master`.
6. Tell the owner the alpha number and whether every pilot needs it (a protocol bump: yes).

## Checklist

1. **Release branch.** A minor release is `release-X.Y`. Check that every feature branch for it is merged and was reviewed first (`review-task`), and that every fix merged into `master` since the last release is in it too. A patch release is `master` itself, with its reviewed fix branches merged. `git status` is clean, no game files staged.
2. **CHANGELOG.md.** The release notes come from `## X.Y.Z (YYYY-MM-DD)`. For a minor release, fold the pre-release headings into it; for a patch release, rename `## Unreleased` to it. Leave an empty `## Unreleased` above it. Done when `.\tools\release_notes.ps1 -Key X.Y.Z` prints the notes and every user-visible change is in them.
3. **Build and tests.** `.\installer\build-installer.ps1 -Version X.Y.Z -Clean` with no warnings, then `.\tools\test\gates.ps1`.
4. **Live install test** (follow `live-test` rules; the owner must be present, because the MSI is per machine and needs UAC):
   - Install the previous published MSI (`gh release download vPREV --pattern '*.msi'`), start the game once, quit.
   - Install the new MSI over it (upgrade). Check `lazysf2.log` shows the new build with its hooks installed, and `lazysf2.manifest.txt` is right.
   - Uninstall from Windows Apps. The game folder must be back to stock: hash-compare against the game backup. Only files in the manifest may be gone.
5. **Owner OK**, then tag `vX.Y.Z` (must match `^\d+\.\d+\.\d+$`; a tag with a stage suffix is refused) and push it with `master`:
   ```powershell
   # Minor release: bring release-X.Y into master first.
   git switch master; git merge --no-ff release-X.Y; git tag vX.Y.Z; git push origin master vX.Y.Z
   # Patch release: the fixes are already merged into master.
   git switch master; git tag vX.Y.Z; git push origin master vX.Y.Z
   ```
6. **Watch the Release workflow** (it builds from scratch, attests, creates the release):
   ```powershell
   gh run list --workflow Release --limit 1
   gh run watch <run-id> --exit-status
   ```
7. **Verify the release.** `gh release view vX.Y.Z` must list `Lazy-SF2-Patch-X.Y.Z.msi`, `Lazy-SF2-Patch-X.Y.Z-Setup.exe`, `Lazy-SF2-Patch-X.Y.Z-Manual.zip`, `Lazy-SF2-Patch-X.Y.Z-Tacview-AddOn.zip` and `SHA256SUMS.txt`, with the changelog notes. Spot-check one file with `gh attestation verify <file> --repo <owner>/<repo>`.
8. **Clean up.** Delete merged branches (local and remote) and their worktrees (`git worktree remove`, `git branch -d`). Merge the matching `lazy-sf2-recon` branches there (same flow, owner's OK). Stop any agents whose work landed.

## Report

Version, tag, workflow run result, asset list, what was tested live (and what was not), branches removed.
