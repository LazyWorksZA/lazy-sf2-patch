---
name: review-task
description: Review a branch or task before merge - build a diff package, brief a fresh-context reviewer, pick the model tier, and run the fix loop with scoped re-reviews. Use after an implementer finishes a task or branch.
---

# Review a task

Reviews never merge or push. Merging into `master` or a release branch needs the owner's explicit OK (AGENTS.md).

## 1. Build the review package

Run in the task's worktree, with everything committed. `-Into` is `master` for a fix to the production version, `release-X.Y` for work on the next version (AGENTS.md, Workflow).

```powershell
.\tools\test\review_package.ps1 -Into <master or release-X.Y> -Out <scratch>\review-<task>.diff -Evidence <file>, <file>
```

If it lists C++ lines over 160 characters, wrap them, commit, and write the package again under a new name. Then queue `.\tools\test\check.ps1` for the commit, and start the reviewer when the last line says `package: <file>`: the review and the gates run side by side. If the owner has already approved the merge, leave `check.ps1` out: `tools\land.ps1` runs it on the merged code, so queue that once the review is clean.

The evidence files go at the end of the package: output, not claims. It is complete when each new check is accounted for:

- **Red:** for each new check, the run in which it failed: against a stub or missing code, or from `tools/test/break_check.py`.
- **Green:** the whole run of each net test group with new checks (`--group`), to its `ALL PASSED`, built from the reviewed code. Add the output of `check.ps1` if it is there already.
- **Checks that never failed:** the package lists them itself, from the red and green runs. Make each new one fail, or say in the brief why it cannot, before the review.
- **Lists:** the search output for each class, vtable or module that the change lists.
- **Live:** the folder of each flight, and what the flight did not show.

Keep the package in the scratch folder, never in the repo.

## 2. Brief the reviewer

The reviewer has fresh context, so give it everything and none of your conclusions.

```
Review the change in <package path> (worktree <path>, BASE..HEAD).
Spec: <the task text / brief section, verbatim>
Read AGENTS.md first; it is binding (no game files, RVA build checks, minimal comments, CHANGELOG entry).
1. Spec check: each requirement, marked pass or fail, with evidence.
2. Findings, graded Critical (wrong behaviour, crash, rule break), Important (likely bug, missing test or changelog), Minor (style).
   Each finding: file:line and the concrete failure scenario. No finding without a scenario.
3. If a wire struct or the meaning of a field changed, check that kVersion's history comment in src/net/protocol.h says so.
4. If the change lists game classes, vtables or modules, the package must hold the search output that shows the list is complete (`sf2x.py vtables`, in lazy-sf2-recon). Missing output is an Important finding.
5. For each changelog claim, name the test or live check that shows it. A claim with neither is an Important finding: cut it or test it.
6. Read the package's list of checks that never failed. Each new check in it, a check that is in no passing run, or `NOT LOOKED FOR` for a change with net tests, is an Important finding unless the brief explains it.
7. For a check, a test or a report, look for an input where it says success after a failure. If a test repeats a measurement, a failure in a discarded try must still turn it red. For code that deletes, renames or overwrites a file, try that file under another path (a link, a short 8.3 name).
8. For each merge under "merges resolved by hand", account for every dropped line: it is elsewhere in the result, or its removal is meant. A line with neither is an Important finding.
9. Prove a suspected race, hang or crash with a small experiment in <scratch>. The machine is shared: no full builds or test suites.
10. Reply in under 200 words. Write Minor findings to <scratch>\review-<task>-minors.md, not in the reply.
Do not edit code, commit or merge.
```

## 3. Model tiers

- First review of a task: the most capable model.
- Scoped re-review of a fix round (only the fix commits and the findings they answer): a mid-tier model.
- Implementer: start on the lowest tier that fits (Haiku for exact, mechanical edits; Sonnet for the rest). The brief names the checks that mean done and a limit, normally two fix rounds. If a check still fails at the limit, move up one tier and hand over what was tried. Going above Sonnet needs the owner's OK.

## 4. Fix loop

1. Keep the worktree as it is while `check.ps1` runs. If it is still queued when there are findings to fix, stop it, and queue it again for the fixed commit.
2. The implementer fixes Critical and Important findings in new commits (no history rewriting) and answers each finding: fixed (commit) or disagreed (reason).
3. Re-review only the fix range (`git diff -U10 <old HEAD>..HEAD`) against those findings. Do not reopen settled ground.
4. Record every finding with its ruling (fixed, rejected with reason, deferred) in one comment on the ticket, the Minors from the scratch file included: nothing else keeps that file. Done when each finding of each round is in it.
5. Repeat until no Critical or Important remain and `check.ps1` has passed on a commit of this branch (not needed when the merge is already approved, see step 1). For fixes made after that pass, run the net test groups they affect: `tools\land.ps1` runs the full check on the merged code.
6. Run the **long proof** (many repeated runs) if the task needs one. It comes this late because a change to the code it proves starts it again; the reviewer's brief says that it is still to come.
7. Report to the owner: spec status, rulings, open Minors, the commit that passed the full check and what came after it, live-test status (see `live-test`).
8. Stop reviewer and implementer agents once the work is merged or abandoned.
