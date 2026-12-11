# Contributors

## Ariq — northriq505

Fork owner. Came up with the idea, set the scope and the order of work
(ModLoader first, then CLEO), and live-tested every build on his own phone
(POCO X5 5G), reporting exactly what happened with screenshots and video —
including when things did not work, which is how the CLEO loader bug was found.
Owns the game copy and all the mods used for testing.

- GitHub: https://github.com/northriq505

## Boxten — Ariq's AI assistant

Implemented the host code on this branch: ModLoader v1 (loose-file override),
ModLoader v2 (`.img` entry replacement), the CLEO runtime (Stage 1 and 1.1,
including the loader-bug fix), the Android_unprotected move, and the live-test
diagnostics. Also wrote the documentation on this branch.

Boxten is an AI assistant, **not a separate GitHub account**. GitHub's
contributor list is computed from commits, so Boxten's name appears here and in
the `Co-authored-by: Boxten` trailers on the commits — not as a GitHub user.
The commits themselves are authored by Ariq (northriq505).

## Upstream

- **JesusOkay** — https://github.com/JesusOkay — author of GTA San Androidas,
  the project this fork builds on.
- **chocoguy** — MacAndreas, the static-recompilation base.
- **CookiePLMonster** (SilentPatch), **ThirteenAG** (Widescreen Fix,
  Project2DFX) — the classic PC mods built into the host.

See [MODLOADER-CLEO.md](MODLOADER-CLEO.md) for what was built on this branch,
and the main [README](README.md) for the upstream project.
