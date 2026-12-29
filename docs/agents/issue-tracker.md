# Issue tracker: GitHub Issues of the private recon repo

Tickets for this repo are GitHub issues of the private `LazyWorksZA/lazy-sf2-recon` repository. Use the `gh` CLI, and always pass `-R LazyWorksZA/lazy-sf2-recon`: inside this repo, `gh` picks the public one.

**Never put an issue, spec or ticket in this repo**, neither as a file nor as a GitHub issue. This repo is public, and tickets and specs for game features describe the game engine. Engine findings stay private (see AGENTS.md ground rules 1 and 6).

## What lives where

- **Tickets:** GitHub issues, with their comments, labels, milestone and blocking links.
- **Specs, plans and test checklists:** comments on their issue, one comment each, starting with a heading that says what it is (`# Spec`, `# Plan`). Edit the comment when it changes; don't post a second version. Link the current ones from the issue's body or its latest status comment. Never add them as files to either repo.
- **Findings about the game:** the knowledge base and notes in `../lazy-sf2-recon` (`kb/`, `recon-notes.md`, `network-recon.md`), committed there on a branch in its own worktree. The main checkout stays on `master`, so that every session reads the current notes. Link them from the issue.
- **Order of work:** the pinned issue "Roadmap" gives the order of the milestones, one row each. Each milestone's description gives the order of its tickets and why. What a ticket waits for is only in its blocking links. GitHub does not link a bare `#<n>` in a milestone description, so write a full link there.
- **Files in `../lazy-sf2-recon/issues/`** are from before 2026-12-26 and stay as history. Don't add new ones.
- **Tickets from before 2026-12-24:** files at `../lazy-sf2-recon/issues/<feature-slug>/issues/<NN>-<slug>.md`. The resolved ones stay as history; the ones that were open hold a link to their issue. Don't add new ones.

## Conventions

- **Labels:** one category (`bug`, `enhancement`) and one state (`needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`). A new issue gets `needs-triage`.
- **Create:** `gh issue create -R LazyWorksZA/lazy-sf2-recon --title "..." --body-file <file> --label bug --label needs-triage`. Write the body to a file first: Windows paths get mangled in a shell string.
- **Read:** `gh issue view <n> -R LazyWorksZA/lazy-sf2-recon --json number,title,body,labels,milestone,comments`. The agent brief is usually in a comment. Read the body and the comments: `gh issue view <n> --comments` prints only the comments.
- **List:** `gh issue list -R LazyWorksZA/lazy-sf2-recon --state open`, with `--label` or `--milestone` as needed.
- **Comment:** `gh issue comment <n> -R LazyWorksZA/lazy-sf2-recon --body-file <file>`. A comment holds at most 65,536 characters.
- **Read or edit one comment** (a spec or plan): `gh api repos/LazyWorksZA/lazy-sf2-recon/issues/comments/<id> --jq .body`, and `gh api --method PATCH repos/LazyWorksZA/lazy-sf2-recon/issues/comments/<id> -F body=@<file>`. The id is the number at the end of its link.
- **Change the state:** `gh issue edit <n> -R LazyWorksZA/lazy-sf2-recon --add-label "..." --remove-label "..."`
- **Blocking:** GitHub's issue dependencies: `gh api --method POST repos/LazyWorksZA/lazy-sf2-recon/issues/<n>/dependencies/blocked_by -F issue_id=<id>`. `<id>` is the blocker's database id (`gh api repos/LazyWorksZA/lazy-sf2-recon/issues/<blocker> --jq .id`), not its number.
- **Correct a brief:** edit the brief's comment itself, so that the ticket holds one version of each number. If the body or a later comment disagrees with the brief, the newest text wins; fix the brief before you start.
- **Close:** `python tools/close_ticket.py <n> --comment <file>`: it posts the comment (what was done, and the commit), closes the ticket and lists every line of an open milestone that names it. The labels stay as they are. Close a fixed bug when the fix is merged, its acceptance criteria are met and its findings are merged into recon `master`. Checks that need other people don't keep a ticket open: put them in the acceptance flight with the fewest pilots that can do them. Then remove or update each listed line: a ticket can be named in several milestones, and a line can be out of date for other tickets too. The blocking links need no change. Change the Roadmap only when it names the ticket, or when a milestone is closed, added, renamed or moved.
- A ticket belongs to the session working on it. Add your findings to another session's ticket as a comment; don't rewrite its body.
- In this public repo's commits, code and changelog, don't refer to an issue by a bare `#<n>`: it would link to this repo.

## Pull requests as a triage surface

No.

## When a skill says "publish to the issue tracker"

Create an issue as above. A spec or plan goes into a comment on its issue, also when a skill names a file path for it.

## When a skill says "fetch the relevant ticket"

Read the issue as above, comments included. A bare number means an issue in `lazy-sf2-recon`.

## Wayfinding operations

Used by `/wayfinder`. The **map** is one issue, with **child** issues as tickets.

- **Map:** an issue with the label `wayfinder:map` (the Notes / Decisions-so-far / Fog body). Create the `wayfinder:` labels when they are first needed.
- **Child ticket:** a sub-issue of the map: `gh api --method POST repos/LazyWorksZA/lazy-sf2-recon/issues/<map>/sub_issues -F sub_issue_id=<id>` (the child's database id). The label `wayfinder:<type>` gives its type (`research`, `prototype`, `grilling`, `task`).
- **Blocking:** as above. A ticket is unblocked when every blocker is closed.
- **Frontier:** the map's open sub-issues without an assignee and without an open blocker; the first in map order wins.
- **Claim:** `gh issue edit <n> -R LazyWorksZA/lazy-sf2-recon --add-assignee @me`, before any work.
- **Resolve:** comment with the answer, close the issue, then add a context pointer (gist + link) under `## Decisions so far` in the map.
