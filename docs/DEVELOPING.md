# Developer notes

Moved out of `CLAUDE.md` on 2026-12-29. Paths are those of the build machine's agent account.

## Multi-Window Memory Constraints (System 7 Color)

On System 7 with Color QuickDraw, a shared 8-bit GWorld offscreen buffer (~300KB at 640x480) is used for flicker-free rendering. Combined with per-page item arrays (298 bytes × item count with Gopher+), memory is the primary constraint for multi-window support:

- **System 6 (monochrome)**: 1-bit offscreen (~22KB). Memory is rarely an issue.
- **System 7 (color)**: 8-bit shared GWorld (~300KB) + per-window item arrays.
- **GopherItem size**: ~298 bytes each (display[100] + selector[128] + host[64] + Gopher+ fields). A large directory (1500+ items) uses ~435KB.
- **Practical window limits**: 2-3 windows with large directories on 4MB. Item array growth (128→256→512→1024→2000) fails silently when heap is exhausted - second/third windows may show fewer items than the first.
- Allocation failures show as "Connection failed" or truncated item lists - the item array `NewPtr` returns NULL and stops adding items at the current capacity boundary (256, 512, 1024).

## Tuning for More Memory

The SIZE resource controls how much memory MultiFinder/System 7 gives Geomys. Default values by preset:

| Preset | Preferred | Minimum | Max Windows |
|--------|-----------|---------|-------------|
| Minimal | 512KB | 256KB | 1 |
| Lite | 1024KB | 768KB | 2 |
| Full | 2560KB | 1536KB | 3 |

On machines with more RAM (8MB, 32MB+), increase the SIZE resource clamp in `scripts/build.sh` (lines 216-221) to give Geomys a larger heap partition:

```bash
# Example: raise full preset to 8MB preferred / 4MB minimum
local max_pref=8192
local max_min=4096
```

Users can also adjust memory after building via Finder's "Get Info" on the Geomys application - change "Application Memory Size" to the desired value. This does not require rebuilding.

## Releases & Artifact Verification

`scripts/release.sh vX.Y.Z` builds all 4 editions (`build.sh --clean --preset {full,lite,minimal,512ke}` → 12 artifacts: `.dsk`/`.hqx`/`.sit`; 512ke links a fresh talkip clone pinned by `TALKIP_REF`, default `v0.1.0`) then tries to publish to Forgejo/GitHub; with no `FORGEJO_TOKEN`/`gh auth` it skips publishing and leaves the artifacts in `build/` (ready for Macintosh Garden upload). The build stamps the version only if tag `vX.Y.Z` is at **HEAD** — bump `CMakeLists.txt`, the resource file (`geomys.r` + its `'vers'` resources), and `docs/About Geomys`, finalize CHANGELOG, then commit + tag before building.

Verify artifacts host-side (no Mac): `.dsk` via `hmount` (valid HFS + app); `.hqx` via `hexbin` (decoded `.bin` differs only in MacBinary header dates — resource fork is byte-identical); `.sit` via `macunpack -f` (resource fork byte-identical). To confirm a `.sit` opens in real StuffIt, test in **Basilisk/System 7** (System 6 has no Expander). Details in the `reference_release_and_artifact_verification` and `reference_sit_stuffit_basilisk_test` memories.

## Emulator: Snow (System 6 - Primary)

- **Launch**: `DISPLAY=:0 ~/emulators/snow/snowemu ~/emulators/snow/geomys.snoww &`
- **Networking**: DaynaPORT SCSI/Link, NAT mode. Host services reachable at the host's LAN address (in the gitignored `CLAUDE.local.md`) (NOT the 10.0.0.1 gateway)
- **Deploy**: `./scripts/deploy.sh --target snow --auto-open` handles kill → build → copy → relaunch

## Emulator: Basilisk II (System 7 - Secondary)

- **Launch**: `~/emulators/basilisk/launch.sh`
- **Deploy**: `./scripts/deploy.sh --target basilisk` (copies to ExtFS shared dir - no Basilisk restart needed, just reopen the app inside the emulator)
- **System 6 incompatible** - Basilisk II cannot run System 6. Use Snow for System 6 testing.

## Emulator Rules (Critical - Violations Cause Data Corruption)

- **Never update a disk image while Snow is running** - the image is memory-mapped; corruption will result. Stop Snow by **explicit PID and verify** first — `pkill -f snowemu` matches the calling shell's own command line (self-kill, spurious exit 144) and `pkill -x` is unreliable: `P=$(pgrep -x snowemu); [ -n "$P" ] && kill -9 $P; sleep 2; pgrep -x snowemu` (must be empty). A stale instance left running while you deploy yields two Snows + a disk modified under one → "?" boot floppy (HFS usually survives; verify with `hmount`/`hls`).
- **Never run multiple Snow instances** or Snow and Basilisk II simultaneously - they share the X11 display.
- **Never hard-kill Basilisk II repeatedly** - corrupts the disk image and `sheep_net` kernel module. Quit from inside the emulator (Special > Shut Down) when possible. If you must kill externally, do it once and reset before relaunching:
  ```bash
  sudo rmmod sheep_net && sudo modprobe sheep_net
  cp ~/GlobalTalk\ System\ 761\ HD.hda ~/emulators/disks/system7.hda
  ```
- **Use `scrot` for screenshots, NEVER ImageMagick `import`** - `import` grabs the X pointer and permanently breaks Snow mouse input.
  ```bash
  DISPLAY=:0 scrot -u /tmp/screenshot.png    # Focused window only
  ```
- **GUI automation requires XTEST incremental motion** - `xdotool mousemove` and `XWarpPointer` do NOT work with Snow. Use the canonical library: `~/emulators/scripts/snow_automation.py`
- **Mac Plus M0110 keyboard has no Escape or Control keys.** Snow faithfully emulates this - X11 Escape/Control keysyms are ignored.
  - Escape: Cmd+. (Right Alt + period)
  - Ctrl+letter: Option+letter (Left Alt + letter)
- Always set `DISPLAY=:0` when launching Snow or Basilisk II

## Gopher Protocol

### Canonical Types (MVP)
- 0: Text file
- 1: Directory (submenu)
- 2: CSO phone-book server
- 3: Error
- 4: BinHex encoded file
- 5: DOS binary archive
- 6: UUEncoded text file
- 7: Search query (full-text index)
- 8: Telnet session pointer
- 9: Binary file
- g: GIF image
- I: Generic image
- T: TN3270 telnet session

### Non-Canonical Types (MVP)
- d: Document (PDF/Word)
- h: HTML
- i: Informational message (display only)
- p: PNG image
- r: RTF document
- s: Sound file
