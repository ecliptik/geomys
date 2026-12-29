# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

Geomys is a Gopher browser for classic Macintosh (68000/Macintosh Plus) written in C, targeting System 6.0.8 with MacTCP. Implements RFC 1436 (Gopher) and RFC 4266 (Gopher URI scheme).

## Target Platform Constraints

- Motorola 68000 CPU only (no PowerPC, no 68020+ instructions)
- 4 MiB RAM on Macintosh Plus
- System 6.0.8 primary target
- MacTCP for networking
- Monochrome only for MVP
- Latency and responsiveness are critical priorities

Memory decides how many windows fit (System 7 in color above all), and `NewPtr` fails silently when the heap is
full: sizes, presets and how to raise them are in `docs/DEVELOPING.md`. The accepted Gopher item types are there too.

## Build System

- Cross-compile on Linux using [Retro68](https://github.com/autc04/Retro68) toolchain
- Toolchain built from source, installed at `Retro68-build/toolchain/` (in-repo, gitignored)
- Source cloned at `Retro68/` (in-repo, gitignored)
- Build: `./scripts/build.sh` (re-use build.sh and release.sh patterns from Flynn)
- CMake flag: `-m68000` for Mac Plus compatibility
- Target artifacts: 800K `.dsk` floppy images and `.hqx` (BinHex) compressed binaries
- Retro68 API quirks vs classic Toolbox: `qd.thePort` not `thePort`, `GetMenuHandle` not `GetMHandle`, `AppendResMenu` not `AddResMenu`, `LMGetApplLimit()` not `GetApplLimit`

### Debug Build Flag

`--debug` enables `GEOMYS_DEBUG` which adds diagnostic info to the status bar (item counts, timing). Example: `./scripts/build.sh --preset minimal --debug`

### Feature Flags

Per-feature CMake options are defined in `CMakeLists.txt` and surfaced via `--flag`/`--no-flag` in `scripts/build.sh`. See `docs/BUILD.md` for the full table. `GEOMYS_UTF8` (auto-detected UTF-8 decoding for directory titles and text content, transcoding to Mac Roman with a CP437 fallback) is ON in full and lite presets, OFF in minimal (mirrors `GEOMYS_CP437`).

### Releases

`scripts/release.sh vX.Y.Z` builds every edition and publishes when it has a token. Read "Releases & Artifact
Verification" in `docs/DEVELOPING.md` first: the version is stamped only when the tag is at **HEAD**.

## Testing

Emulator infrastructure lives in `/home/claude/emulators/`. See its docs for full details:
- `docs/TESTING.md` - build-deploy-test workflows for both emulators
- `docs/SNOW.md` - Snow emulator config, networking, keyboard
- `docs/SNOW-GUI-AUTOMATION.md` - X11/XTEST coordinate system and automation techniques

**IMPORTANT: Do NOT launch Snow, deploy to disk images, or run any automated testing unless the user explicitly asks. All testing and QA is done by the human. Only build and deploy when asked.**

**Before you start, stop or feed an emulator, read the emulator sections of `docs/DEVELOPING.md`.** The ones that
destroy data or the session:

- **Never update a disk image while Snow is running**: it is memory-mapped, and the image is corrupted. Stop Snow by its
  PID and check that it is gone; `pkill -f snowemu` kills your own shell.
- **Never run two Snows, or Snow and Basilisk II, at once**: they share the display and the disks.
- **Never hard-kill Basilisk II repeatedly**: it corrupts the disk image and the `sheep_net` module.
- **Never use ImageMagick `import` for a screenshot**: it breaks Snow's mouse for good. Use `scrot`.

## Repository Conventions

- Git remote (primary): `origin`, the private Forgejo on the tailnet (`ecliptik/geomys`). Don't write its hostname into this repo; it's mirrored publicly
- GitHub (public): `https://github.com/ecliptik/geomys` - auto-mirrored from Forgejo; issues and pull requests are handled here
- GitHub Pages: marketing site at `https://ecliptik.github.io/geomys/`, served from `/docs` on `main` (`docs/index.html` + `docs/style.css`; hero images reference `docs/screenshots/` directly)
- Never push directly to GitHub - only push to Forgejo (primary). Releases are created on both via `release.sh`.
- Use feature branches for new features, squash commits when merging to main
- Never use git worktrees when working with agent teams
- Commits carry Claude Code's model-qualified attribution trailer (e.g. `Co-Authored-By: Claude Opus 4.8 <noreply@anthropic.com>`, naming the running model); no custom commit hook
- Always create a plan for implementing a feature and break into multiple phases
- Include short SHA in About Geomys for build identification
- Do NOT commit: disk images, GEOMYS.md, or other non-source artifacts
- Maintain: README.md, CHANGELOG.md
- Always print the full path of created disk images
- When taking screenshots of Snow, always crop to show only the full System 6 desktop

## Agent Teams

When creating a team, always include:
- **UI/UX reviewer** - reviews and offers guidance to keep Geomys aligned with Apple HIG
- **Macintosh 68000 and C expert** - reviews and offers guidance on performance, architecture, and feature implementation
- **Technical writer** - updates documentation as development progresses (CHANGELOG.md, README.md, docs/, About Geomys)

## Architecture

- Use C, optimize hot paths with assembly when needed
- Use native Macintosh toolkits (QuickDraw)
- Double buffering for smooth, flicker-free GUI
- Fully modularized build with feature flags (similar to Flynn)
- Code should be easy to understand and extend - break into modules, avoid large files
- Align with Apple Human Interface Guidelines (see references)
- Create About Geomys as TeachText document in docs/ (resource type `ttro`, reference Flynn's `docs/About Flynn`)
- When building the MVP, keep future features in mind to make them easier to implement later (keyboard nav, favorites, 256 color, themes, multi-window, System 7)
- All code is reviewed by Codex

## UI Design

- Web browser-style experience: address bar, back/forward/refresh/home, status bar
- Menus: File, Edit, Favorites, Options
- Monochrome for MVP
- Think like a 1980s Macintosh UI/UX designer
- Reference: Apple Human Interface Guidelines 1992

## Reference Material

- Flynn (sibling project): `/home/claude/git/flynn` - follow similar patterns for build, docs, architecture
- Macintosh Human Interface Guidelines: `/home/claude/git/flynn/references/Human_Interface_Guidelines_1992.pdf`
- How to Write Macintosh Software: `/home/claude/git/flynn/references/How_To_Write_Macintosh_Software_1988.pdf`
- C Programming Techniques for Macintosh: `/home/claude/git/flynn/references/C_Programming_Techniques_for_the_Macintosh_1989.pdf`
