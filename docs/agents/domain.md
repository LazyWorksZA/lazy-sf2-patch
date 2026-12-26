# Domain docs

How the engineering skills should consume this repo's domain documentation when exploring the codebase.

## Two places, split by what is public

- **This repo (public):** `GLOSSARY.md` at the repo root and `docs/adr/` hold only the mod's own terms and decisions: the installer, settings, the manifest, logging, the build, and features as players see them.
- **`lazy-sf2-recon` (private, next to this repo):** everything about the game engine. That covers its services and interfaces (`MSN`, `NET`, `OBJ`…), slots, object flags, RVAs, file formats, and decisions that rest on them. Its `kb/` is the knowledge base; put an engine glossary or engine ADRs there when they are needed.

Never write a game-engine term definition, RVA or engine-based decision into this repo's `GLOSSARY.md` or `docs/adr/` (AGENTS.md ground rules 1 and 6).

## Before exploring, read these

- **`GLOSSARY.md`** at the repo root, for the mod's own vocabulary.
- **`docs/adr/`**: read ADRs that touch the area you're about to work in.
- For engine work, **`../lazy-sf2-recon/kb/README.md`** and the pages it points to.

If any of these files don't exist, **proceed silently**. Don't flag their absence; don't suggest creating them upfront. The `/domain-modeling` skill creates them lazily when terms or decisions actually get resolved.

## File structure

Single context:

```
lazy-sf2-mods/            (public)
├── GLOSSARY.md
├── docs/adr/
└── src/
lazy-sf2-recon/           (private)
├── kb/                   ← engine knowledge base (and engine glossary/ADRs when needed)
└── issues/               ← old specs and tickets, history only (see issue-tracker.md)
```

## Use the glossary's vocabulary

When your output names a domain concept (in an issue title, a refactor proposal, a hypothesis, a test name), use the term as defined in the glossary. Don't drift to synonyms the glossary explicitly avoids.

If the concept you need isn't in the glossary yet, that's a signal: either you're inventing language the project doesn't use (reconsider) or there's a real gap (note it for `/domain-modeling`).

## Flag ADR conflicts

If your output contradicts an existing ADR, surface it explicitly rather than silently overriding:

> _Contradicts ADR-0007 (…), but worth reopening because…_
