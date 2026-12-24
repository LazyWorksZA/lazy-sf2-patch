# Issue tracker: local markdown in the private recon repo

Issues and specs for this repo live as markdown files in the private `lazy-sf2-recon` repository, checked out next to this one, under `issues/`. They are committed there.

**Never put an issue, spec or ticket in this repo.** This repo is public, and specs for game features describe the game engine. Engine findings stay private (see AGENTS.md ground rules 1 and 6).

## Conventions

- One feature per directory: `../lazy-sf2-recon/issues/<feature-slug>/`
- The spec is `../lazy-sf2-recon/issues/<feature-slug>/spec.md`
- Implementation issues are one file per ticket at `../lazy-sf2-recon/issues/<feature-slug>/issues/<NN>-<slug>.md`, numbered from `01`, never a single combined tickets file
- Triage state is recorded as a `Status:` line near the top of each issue file
- Comments and conversation history append to the bottom of the file under a `## Comments` heading
- A ticket belongs to the session working on it. Send that session your findings, and commit only to your own tickets.

## When a skill says "publish to the issue tracker"

Create a new file under `../lazy-sf2-recon/issues/<feature-slug>/` (creating the directory if needed), and commit it in the recon repo on a branch, not on its `master`.

## When a skill says "fetch the relevant ticket"

Read the file at the referenced path. The user will normally pass the path or the issue number directly.

## Wayfinding operations

Used by `/wayfinder`. The **map** is a file with one **child** file per ticket.

- **Map**: `../lazy-sf2-recon/issues/<effort>/map.md` (the Notes / Decisions-so-far / Fog body).
- **Child ticket**: `../lazy-sf2-recon/issues/<effort>/issues/NN-<slug>.md`, numbered from `01`, with the question in the body. A `Type:` line records the ticket type (`research`/`prototype`/`grilling`/`task`); a `Status:` line records `claimed`/`resolved`.
- **Blocking**: a `Blocked by: NN, NN` line near the top. A ticket is unblocked when every file it lists is `resolved`.
- **Frontier**: scan `../lazy-sf2-recon/issues/<effort>/issues/` for files that are open, unblocked, and unclaimed; first by number wins.
- **Claim**: set `Status: claimed` and save before any work.
- **Resolve**: append the answer under an `## Answer` heading, set `Status: resolved`, then add a context pointer (gist + link) under the `## Decisions so far` heading in `map.md`.
