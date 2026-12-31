---
name: cut-release
description: Cut a Lazy SF2 Patch release - verify the release branch, live-test the MSI install, upgrade and uninstall, date the changelog, merge and tag only with the owner's OK, then watch the Release workflow and clean up. Use when preparing or publishing a vX.Y.Z release.
---

# Cut a release

Never merge to `master`, tag or push without the owner's explicit OK for that step (AGENTS.md). Do not open pull requests.

## Branches

- **`master`** is the latest production release, plus any patch-release fixes. It never holds pre-release work.
- **`release-X.Y`** collects the next version. Its feature branches are merged into it, and its pre-releases are built from it. A final `X.Y.0` merges it into `master`.
- **A patch release** (`X.Y.Z`, Z > 0) is cut from `master` after a fix branch is merged into it. The same fix is merged into the open `release-X.Y` too.

## Checklist

1. **Release branch.** A minor release is `release-X.Y`. Check that every feature branch for it is merged and was reviewed first (`review-task`), and that every fix merged into `master` since the last release is in it too. A patch release is `master` itself, with its reviewed fix branches merged. `git status` is clean, no game files staged.
2. **CHANGELOG.md.** Rename `## Unreleased` to `## X.Y.Z (YYYY-MM-DD)` (the workflow extracts the release notes by that heading), and add a fresh empty `## Unreleased` above it. Check every user-visible change is listed.
3. **Build and tests.** `.\installer\build-installer.ps1 -Version X.Y.Z -Clean` with no warnings, then `tools\test\check-win7-imports.ps1 build\Release\winmm.dll`, `tools\test\test_manual_zip.ps1`, `build\Release\tools\lazysf2-net-tests.exe` and `dotnet test installer\LazyWorks.SF2Patch.Manager.Tests`.
4. **Live install test** (follow `live-test` rules; the owner must be present, because the MSI is per machine and needs UAC):
   - Install the previous published MSI (`gh release download vPREV --pattern '*.msi'`), start the game once, quit.
   - Install the new MSI over it (upgrade). Check `lazysf2.log` shows the new build with its hooks installed, and `lazysf2.manifest.txt` is right.
   - Uninstall from Windows Apps. The game folder must be back to stock: hash-compare against the game backup. Only files in the manifest may be gone.
5. **Owner OK**, then tag `vX.Y.Z` (must match `^\d+\.\d+\.\d+$`) and push it with `master`:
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
