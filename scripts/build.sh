#!/bin/bash
# Build Geomys for classic Macintosh using Retro68 toolchain
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
TOOLCHAIN="$SCRIPT_DIR/Retro68-build/toolchain/m68k-apple-macos/cmake/retro68.toolchain.cmake"
BUILD_DIR="$SCRIPT_DIR/build"

# Creator code — 4-char Mac OSType identifying this app. Change when
# porting this script to another project.
CREATOR_CODE="GEOM"

# Shared Mac tooling (sit archiver, macbinary_split.py) lives outside
# the repo so it can be reused across Flynn, Geomys, etc.
EMULATORS_DIR="${EMULATORS_DIR:-$HOME/emulators}"
SIT_BIN="$EMULATORS_DIR/tools/sit/sit"
MACBIN_SPLIT="$EMULATORS_DIR/scripts/macbinary_split.py"

# --- Feature flag defaults (= full preset, all ON) ---
GEOMYS_OFFSCREEN=ON
GEOMYS_STATUS_BAR=ON
GEOMYS_FAVORITES=ON
GEOMYS_COLOR=ON
GEOMYS_THEMES=ON
GEOMYS_DOWNLOAD=ON
GEOMYS_GOPHER_PLUS=ON
GEOMYS_GLYPHS=ON
GEOMYS_CP437=ON
GEOMYS_UTF8=ON
GEOMYS_STYLES=ON
GEOMYS_CACHE=ON
GEOMYS_CLIPBOARD=ON
GEOMYS_HTML=ON
GEOMYS_TELNET=ON
GEOMYS_DRAG=OFF
GEOMYS_APPLESCRIPT=OFF
GEOMYS_DEBUG=OFF
GEOMYS_TALKIP=OFF
TALKIP_DIR=""          # talkip source; empty = CMake default (../talkip)
GEOMYS_MAX_WINDOWS=3

PRESET=""

# --- Apply preset ---
apply_preset() {
    case "$1" in
        minimal)
            GEOMYS_OFFSCREEN=OFF
            GEOMYS_STATUS_BAR=ON
            GEOMYS_FAVORITES=OFF
            GEOMYS_COLOR=OFF
            GEOMYS_THEMES=ON
            GEOMYS_DOWNLOAD=OFF
            GEOMYS_GOPHER_PLUS=OFF
            GEOMYS_GLYPHS=OFF
            GEOMYS_CP437=OFF
            GEOMYS_UTF8=OFF
            GEOMYS_STYLES=ON
            GEOMYS_CACHE=OFF
            GEOMYS_CLIPBOARD=ON
            GEOMYS_HTML=ON
            GEOMYS_TELNET=ON
            GEOMYS_DRAG=OFF
            GEOMYS_APPLESCRIPT=OFF
            GEOMYS_MAX_WINDOWS=1
            ;;
        lite|macplus)
            GEOMYS_OFFSCREEN=ON
            GEOMYS_STATUS_BAR=ON
            GEOMYS_FAVORITES=ON
            GEOMYS_COLOR=OFF
            GEOMYS_THEMES=ON
            GEOMYS_DOWNLOAD=OFF
            GEOMYS_GOPHER_PLUS=OFF
            GEOMYS_GLYPHS=OFF
            GEOMYS_CP437=ON
            GEOMYS_UTF8=ON
            GEOMYS_STYLES=ON
            GEOMYS_CACHE=OFF
            GEOMYS_CLIPBOARD=ON
            GEOMYS_HTML=ON
            GEOMYS_TELNET=ON
            GEOMYS_DRAG=OFF
            GEOMYS_APPLESCRIPT=OFF
            GEOMYS_MAX_WINDOWS=2
            ;;
        full|default)
            GEOMYS_OFFSCREEN=ON
            GEOMYS_STATUS_BAR=ON
            GEOMYS_FAVORITES=ON
            GEOMYS_COLOR=ON
            GEOMYS_THEMES=ON
            GEOMYS_DOWNLOAD=ON
            GEOMYS_GOPHER_PLUS=ON
            GEOMYS_GLYPHS=ON
            GEOMYS_CP437=ON
            GEOMYS_UTF8=ON
            GEOMYS_STYLES=ON
            GEOMYS_CACHE=ON
            GEOMYS_CLIPBOARD=ON
            GEOMYS_HTML=ON
            GEOMYS_TELNET=ON
            GEOMYS_DRAG=OFF
            GEOMYS_APPLESCRIPT=OFF
            GEOMYS_MAX_WINDOWS=3
            ;;
        512ke)
            # Released 512Ke edition: minimal linked against talkip (no MacTCP)
            apply_preset minimal
            GEOMYS_TALKIP=ON
            ;;
        *)
            echo "Error: unknown preset '$1' (valid: minimal, lite, full, 512ke; macplus is alias for lite)"
            exit 1
            ;;
    esac
}

# --- Parse command-line flags ---
MAKE_ARGS=()
ARGS=("$@")
i=0
# First pass: find and apply preset
while [ $i -lt ${#ARGS[@]} ]; do
    case "${ARGS[$i]}" in
        --preset)
            PRESET="${ARGS[$((i+1))]}"
            apply_preset "$PRESET"
            i=$((i + 2))
            ;;
        --max-windows)
            i=$((i + 2))
            ;;
        --clean)
            i=$((i + 1))
            ;;
        *)
            i=$((i + 1))
            ;;
    esac
done

# Second pass: apply individual overrides
while [[ $# -gt 0 ]]; do
    case $1 in
        --preset)        shift 2 ;;  # already handled
        --clean)         shift ;;    # CMake cache is always cleaned (line 263)
        --offscreen)     GEOMYS_OFFSCREEN=ON;      shift ;;
        --no-offscreen)  GEOMYS_OFFSCREEN=OFF;     shift ;;
        --statusbar)     GEOMYS_STATUS_BAR=ON;     shift ;;
        --no-statusbar)  GEOMYS_STATUS_BAR=OFF;    shift ;;
        --favorites)     GEOMYS_FAVORITES=ON;      shift ;;
        --no-favorites)  GEOMYS_FAVORITES=OFF;     shift ;;
        --color)         GEOMYS_COLOR=ON;           shift ;;
        --no-color)      GEOMYS_COLOR=OFF;          shift ;;
        --download)      GEOMYS_DOWNLOAD=ON;        shift ;;
        --no-download)   GEOMYS_DOWNLOAD=OFF;       shift ;;
        --gopher-plus)   GEOMYS_GOPHER_PLUS=ON;    shift ;;
        --no-gopher-plus) GEOMYS_GOPHER_PLUS=OFF;  shift ;;
        --glyphs)        GEOMYS_GLYPHS=ON;          shift ;;
        --no-glyphs)     GEOMYS_GLYPHS=OFF;         shift ;;
        --cp437)         GEOMYS_CP437=ON;            shift ;;
        --no-cp437)      GEOMYS_CP437=OFF;           shift ;;
        --utf8)          GEOMYS_UTF8=ON;             shift ;;
        --no-utf8)       GEOMYS_UTF8=OFF;            shift ;;
        --styles)        GEOMYS_STYLES=ON;           shift ;;
        --no-styles)     GEOMYS_STYLES=OFF;          shift ;;
        --cache)         GEOMYS_CACHE=ON;            shift ;;
        --no-cache)      GEOMYS_CACHE=OFF;           shift ;;
        --themes)        GEOMYS_THEMES=ON;            shift ;;
        --no-themes)     GEOMYS_THEMES=OFF;           shift ;;
        --clipboard)     GEOMYS_CLIPBOARD=ON;        shift ;;
        --no-clipboard)  GEOMYS_CLIPBOARD=OFF;       shift ;;
        --html)          GEOMYS_HTML=ON;              shift ;;
        --no-html)       GEOMYS_HTML=OFF;             shift ;;
        --telnet)        GEOMYS_TELNET=ON;            shift ;;
        --no-telnet)     GEOMYS_TELNET=OFF;           shift ;;
        --drag)          GEOMYS_DRAG=ON;              shift ;;
        --no-drag)       GEOMYS_DRAG=OFF;             shift ;;
        --applescript)   GEOMYS_APPLESCRIPT=ON;       shift ;;
        --no-applescript) GEOMYS_APPLESCRIPT=OFF;     shift ;;
        --talkip)        GEOMYS_TALKIP=ON;            shift ;;  # TCP/IP over LocalTalk (talkip), no MacTCP
        --talkip-dir)    TALKIP_DIR="$2";             shift 2 ;;
        --debug)         GEOMYS_DEBUG=ON;             shift ;;
        --no-debug)      GEOMYS_DEBUG=OFF;            shift ;;
        --max-windows)   GEOMYS_MAX_WINDOWS="$2";    shift 2 ;;
        *)
            MAKE_ARGS+=("$1")
            shift
            ;;
    esac
done

# --- Dependency resolution ---
# CP437 requires GLYPHS for full rendering
if [ "$GEOMYS_CP437" = "ON" ] && [ "$GEOMYS_GLYPHS" = "OFF" ]; then
    echo "Note: --cp437 requires --glyphs for full rendering, enabling it"
    GEOMYS_GLYPHS=ON
fi
# THEMES requires OFFSCREEN for flicker-free redraw
if [ "$GEOMYS_THEMES" = "ON" ] && [ "$GEOMYS_OFFSCREEN" = "OFF" ]; then
    echo "Note: --themes requires --offscreen for flicker-free redraw, enabling it"
    GEOMYS_OFFSCREEN=ON
fi
# COLOR requires THEMES: the color rendering path draws with theme colors
# (sel_bg/sel_fg, is_dark), so color without themes cannot compile.
if [ "$GEOMYS_COLOR" = "ON" ] && [ "$GEOMYS_THEMES" = "OFF" ]; then
    echo "Note: --color requires --themes (color rendering is theme-driven), disabling color"
    GEOMYS_COLOR=OFF
fi

# --- Compute SIZE resource partition ---
compute_size() {
    local base=100

    # Shared (global) memory costs
    local shared=0
    if [ "$GEOMYS_COLOR" = "ON" ]; then
        [ "$GEOMYS_OFFSCREEN" = "ON" ] && shared=$(( shared + 171 ))
    else
        [ "$GEOMYS_OFFSCREEN" = "ON" ] && shared=$(( shared + 22 ))
    fi
    [ "$GEOMYS_STATUS_BAR" = "ON" ] && shared=$(( shared + 1 ))
    [ "$GEOMYS_FAVORITES" = "ON" ] && shared=$(( shared + 3 ))
    [ "$GEOMYS_GLYPHS" = "ON" ] && shared=$(( shared + 6 ))
    [ "$GEOMYS_CP437" = "ON" ] && shared=$(( shared + 1 ))
    [ "$GEOMYS_GOPHER_PLUS" = "ON" ] && shared=$(( shared + 3 ))
    [ "$GEOMYS_THEMES" = "ON" ] && shared=$(( shared + 2 ))

    # Per-session memory: items(80KB) + text(32KB) + tcp(12KB) + history(4KB) = 128KB
    # Color builds add ~400KB per window for 8-bit GWorld offscreen buffer
    local per_session=128
    [ "$GEOMYS_COLOR" = "ON" ] && per_session=$(( per_session + 400 ))
    [ "$GEOMYS_CACHE" = "ON" ] && per_session=$(( per_session + 100 ))
    local session_total=$(( per_session * GEOMYS_MAX_WINDOWS ))

    # Total with 30% headroom
    local computed=$(( base + shared + session_total ))
    SIZE_PREFERRED=$(( computed * 130 / 100 ))
    SIZE_MINIMUM=$(( SIZE_PREFERRED - 128 ))

    # Clamp — keep SIZE modest to avoid starving system heap
    # on 4MB Mac Plus. Minimum 384/256 ensures adequate heap
    # for CODE segments (~91KB), BSS (~25KB), offscreen, DNS,
    # TCP buffers, and item arrays even in minimal builds.
    # Color builds need more headroom for offscreen GWorlds.
    local max_pref=1024
    local max_min=768
    if [ "$GEOMYS_COLOR" = "ON" ]; then
        max_pref=2560
        max_min=1536
    fi
    # Minimum floors based on window count.
    # MultiFinder honors SIZE resource for heap partition —
    # real hardware testing showed 512/256 is too tight for
    # multi-window builds (Mac Plus, 4MB, MultiFinder).
    local min_pref=512
    local min_min=256
    if [ "$GEOMYS_MAX_WINDOWS" -ge 2 ]; then
        min_pref=1024
        min_min=768
    fi
    [ $SIZE_PREFERRED -lt $min_pref ] && SIZE_PREFERRED=$min_pref || true
    [ $SIZE_MINIMUM -lt $min_min ] && SIZE_MINIMUM=$min_min || true
    [ $SIZE_PREFERRED -gt $max_pref ] && SIZE_PREFERRED=$max_pref || true
    [ $SIZE_MINIMUM -gt $max_min ] && SIZE_MINIMUM=$max_min || true
}

compute_size

# --- Toolchain check ---
if [ ! -f "$TOOLCHAIN" ]; then
    echo "Error: Retro68 toolchain not found at $TOOLCHAIN"
    echo "Build it first:"
    echo "  cd Retro68-build && bash ../Retro68/build-toolchain.bash --no-ppc --no-carbon --prefix=\$(pwd)/toolchain"
    exit 1
fi

# Read version from CMakeLists.txt
VERSION=$(grep -oP 'project\(Geomys VERSION \K[0-9]+\.[0-9]+\.[0-9]+' "$SCRIPT_DIR/CMakeLists.txt")
if [ -z "$VERSION" ]; then
    echo "Warning: Could not read version from CMakeLists.txt, using 'unknown'"
    VERSION="unknown"
fi

# Compute display version: tagged release → version, dev build → short SHA
SHORT_SHA=$(git -C "$SCRIPT_DIR" rev-parse --short HEAD 2>/dev/null || echo "")
GIT_TAG=$(git -C "$SCRIPT_DIR" tag --points-at HEAD 2>/dev/null | grep -x "v${VERSION}" || true)
if [ -n "$GIT_TAG" ]; then
    VERSION_DISPLAY="${VERSION}"
elif [ -n "$SHORT_SHA" ]; then
    VERSION_DISPLAY="${SHORT_SHA}"
else
    VERSION_DISPLAY="${VERSION}"
fi

# Stamp version into resource file for About dialog before building
REZ_FILE="$SCRIPT_DIR/resources/geomys.r"
REZ_BACKUP="$BUILD_DIR/.geomys.r.bak"
mkdir -p "$BUILD_DIR"
cp "$REZ_FILE" "$REZ_BACKUP"
sed -i "s/\"Geomys ${VERSION}\"/\"Geomys ${VERSION_DISPLAY}\"/" "$REZ_FILE"

# Stamp SIZE resource partition (preferred on first line, minimum on second)
sed -i "0,/[0-9]* \* 1024/{s/[0-9]* \* 1024/${SIZE_PREFERRED} * 1024/}" "$REZ_FILE"
sed -i "0,/[0-9]* \* 1024/{s/[0-9]* \* 1024/${SIZE_MINIMUM} * 1024/}" "$REZ_FILE"

# Build (restore .r file on exit, even if build fails)
cleanup() { cp "$REZ_BACKUP" "$REZ_FILE" 2>/dev/null; rm -f "$REZ_BACKUP"; }
trap cleanup EXIT

# talkip source location, when given (release.sh passes a pinned clone)
CMAKE_EXTRA=()
[ -n "$TALKIP_DIR" ] && CMAKE_EXTRA+=(-DTALKIP_DIR="$TALKIP_DIR")

# Clean CMake cache to prevent stale flags from a previous preset
rm -f "$BUILD_DIR/CMakeCache.txt"

cd "$BUILD_DIR"
cmake "$SCRIPT_DIR" -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DGEOMYS_OFFSCREEN="$GEOMYS_OFFSCREEN" \
    -DGEOMYS_STATUS_BAR="$GEOMYS_STATUS_BAR" \
    -DGEOMYS_FAVORITES="$GEOMYS_FAVORITES" \
    -DGEOMYS_COLOR="$GEOMYS_COLOR" \
    -DGEOMYS_DOWNLOAD="$GEOMYS_DOWNLOAD" \
    -DGEOMYS_GOPHER_PLUS="$GEOMYS_GOPHER_PLUS" \
    -DGEOMYS_GLYPHS="$GEOMYS_GLYPHS" \
    -DGEOMYS_CP437="$GEOMYS_CP437" \
    -DGEOMYS_UTF8="$GEOMYS_UTF8" \
    -DGEOMYS_STYLES="$GEOMYS_STYLES" \
    -DGEOMYS_CACHE="$GEOMYS_CACHE" \
    -DGEOMYS_CLIPBOARD="$GEOMYS_CLIPBOARD" \
    -DGEOMYS_THEMES="$GEOMYS_THEMES" \
    -DGEOMYS_HTML="$GEOMYS_HTML" \
    -DGEOMYS_TELNET="$GEOMYS_TELNET" \
    -DGEOMYS_DRAG="$GEOMYS_DRAG" \
    -DGEOMYS_APPLESCRIPT="$GEOMYS_APPLESCRIPT" \
    -DGEOMYS_DEBUG="$GEOMYS_DEBUG" \
    -DGEOMYS_MAX_WINDOWS="$GEOMYS_MAX_WINDOWS" \
    -DGEOMYS_TALKIP="$GEOMYS_TALKIP" \
    "${CMAKE_EXTRA[@]}"
make "${MAKE_ARGS[@]}"

# Fix MacBinary header: Retro68 writes '????' as creator and leaves ctime/mtime
# zero (epoch 1904 in Finder). Patch creator to $CREATOR_CODE, stamp both dates
# with current build time (expressed as Mac local time, the format HFS expects),
# then recalculate the MacBinary II CRC-16 (XMODEM) over header bytes 0-123.
printf '%s' "$CREATOR_CODE" | dd of="$BUILD_DIR/Geomys.bin" bs=1 seek=69 count=4 conv=notrunc 2>/dev/null
python3 -c "
import struct, time, calendar
MAC_EPOCH = 2082844800  # seconds between 1904-01-01 and 1970-01-01
# Mac dates are stored as 'seconds since 1904-01-01 local time'. Convert
# current wall clock by treating the local struct_time as if it were UTC.
now_mac = calendar.timegm(time.localtime()) + MAC_EPOCH
with open('$BUILD_DIR/Geomys.bin', 'r+b') as f:
    hdr = bytearray(f.read(128))
    hdr[91:95] = struct.pack('>I', now_mac)   # creation date
    hdr[95:99] = struct.pack('>I', now_mac)   # modification date
    hdr[122] = 129                            # MacBinary II version
    hdr[123] = 129                            # minimum version to read
    crc = 0
    for b in hdr[:124]:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021 if crc & 0x8000 else crc << 1) & 0xFFFF
    hdr[124:126] = struct.pack('>H', crc)
    f.seek(0)
    f.write(bytes(hdr))
"

# Third-party copyright and license notices: in every download, no exceptions
NOTICES_SRC="$SCRIPT_DIR/THIRD-PARTY-NOTICES"
NOTICES_OUT="$BUILD_DIR/Third-Party Notices"
if [ ! -s "$NOTICES_SRC" ]; then
    echo "Error: $NOTICES_SRC is missing; the downloads must include it"
    exit 1
fi
tr '\n' '\r' < "$NOTICES_SRC" > "$NOTICES_OUT"

# Generate BinHex (.hqx) archive if macutils is available
if command -v binhex >/dev/null 2>&1; then
    # A .hqx holds one file, so the third-party notices go in front of the
    # BinHex data as plain text. Decoders skip everything before the
    # "(This file must be converted with BinHex 4.0)" line; macutils words
    # that line differently, so it's set to the standard text.
    { cat "$NOTICES_SRC"; echo; binhex "$BUILD_DIR/Geomys.bin" |
        sed '1,5s/^(This file must be converted.*/(This file must be converted with BinHex 4.0)/'; } > "$BUILD_DIR/Geomys.hqx"
    echo "BinHex archive created: Geomys.hqx"
else
    echo "Note: Install macutils for BinHex output: sudo apt install macutils"
fi

# Convert About Geomys line endings to Mac CR format, stamping display version
ABOUT_SRC="$SCRIPT_DIR/docs/About Geomys"
ABOUT_OUT="$BUILD_DIR/About Geomys"
if [ -f "$ABOUT_SRC" ]; then
    sed "s/Version ${VERSION}/Version ${VERSION_DISPLAY}/" "$ABOUT_SRC" | tr '\n' '\r' > "$ABOUT_OUT"
fi

# Post-process 800K floppy image: set creator code and add About Geomys
if [ -f "$BUILD_DIR/Geomys.dsk" ]; then
    hmount "$BUILD_DIR/Geomys.dsk"
    hattrib -t APPL -c "$CREATOR_CODE" :Geomys
    if [ -f "$ABOUT_OUT" ]; then
        hcopy -r "$ABOUT_OUT" ":About Geomys"
        hattrib -t ttro -c ttxt ":About Geomys"
    fi
    hcopy -r "$NOTICES_OUT" ":Third-Party Notices"
    hattrib -t ttro -c ttxt ":Third-Party Notices"
    humount
fi

# Generate Stuffit 1.5 archive (.sit) containing Geomys + About Geomys.
# Requires shared tooling at ~/emulators/tools/sit and ~/emulators/scripts/.
# Run `$EMULATORS_DIR/scripts/setup-sit.sh` once to bootstrap.
if [ -x "$SIT_BIN" ] && [ -f "$MACBIN_SPLIT" ]; then
    STAGE="$BUILD_DIR/.sit-staging"
    rm -rf "$STAGE" && mkdir -p "$STAGE"
    python3 "$MACBIN_SPLIT" split "$BUILD_DIR/Geomys.bin" "$STAGE/Geomys"
    if [ -f "$ABOUT_OUT" ]; then
        cp "$ABOUT_OUT" "$STAGE/About Geomys"
        python3 "$MACBIN_SPLIT" make-info "$STAGE/About Geomys" ttro ttxt
    fi
    cp "$NOTICES_OUT" "$STAGE/Third-Party Notices"
    python3 "$MACBIN_SPLIT" make-info "$STAGE/Third-Party Notices" ttro ttxt
    rm -f "$BUILD_DIR/Geomys.sit"
    if (cd "$STAGE" && "$SIT_BIN" -o "$BUILD_DIR/Geomys.sit" Geomys "About Geomys" "Third-Party Notices" >/dev/null); then
        echo "Stuffit archive created: Geomys.sit"
    else
        echo "Warning: sit failed, skipping .sit artifact"
        rm -f "$BUILD_DIR/Geomys.sit"
    fi
    rm -rf "$STAGE"
else
    if [ ! -x "$SIT_BIN" ]; then
        echo "Note: run $EMULATORS_DIR/scripts/setup-sit.sh once to enable .sit output"
    fi
fi

# --- Determine file prefix from preset ---
PRESET_LABEL="${PRESET:-full}"
[ "$PRESET_LABEL" = "macplus" ] && PRESET_LABEL="lite"
[ "$PRESET_LABEL" = "default" ] && PRESET_LABEL="full"
case "$PRESET_LABEL" in
    full)    FILE_PREFIX="Geomys" ;;
    minimal) FILE_PREFIX="Geomys-Minimal" ;;
    512ke)   FILE_PREFIX="Geomys-512Ke" ;;
    *)       FILE_PREFIX="Geomys-Lite" ;;
esac
# Other talkip builds get their own name so they never overwrite a MacTCP edition
if [ "$GEOMYS_TALKIP" = "ON" ] && [ "$PRESET_LABEL" != "512ke" ]; then
    FILE_PREFIX="${FILE_PREFIX}-TalkIP"
fi

# Create versioned copies with preset in filename
cp "$BUILD_DIR/Geomys.bin" "$BUILD_DIR/${FILE_PREFIX}-${VERSION_DISPLAY}.bin"
cp "$BUILD_DIR/Geomys.dsk" "$BUILD_DIR/${FILE_PREFIX}-${VERSION_DISPLAY}.dsk"
[ -f "$BUILD_DIR/Geomys.hqx" ] && cp "$BUILD_DIR/Geomys.hqx" "$BUILD_DIR/${FILE_PREFIX}-${VERSION_DISPLAY}.hqx"
[ -f "$BUILD_DIR/Geomys.sit" ] && cp "$BUILD_DIR/Geomys.sit" "$BUILD_DIR/${FILE_PREFIX}-${VERSION_DISPLAY}.sit"

# --- Build summary ---
ENABLED=""
DISABLED=""
for feat in offscreen statusbar favorites gopher-plus glyphs cp437 utf8 styles cache clipboard color themes download html telnet drag applescript; do
    case $feat in
        offscreen)    val=$GEOMYS_OFFSCREEN ;;
        statusbar)    val=$GEOMYS_STATUS_BAR ;;
        favorites)    val=$GEOMYS_FAVORITES ;;
        gopher-plus)  val=$GEOMYS_GOPHER_PLUS ;;
        glyphs)       val=$GEOMYS_GLYPHS ;;
        cp437)        val=$GEOMYS_CP437 ;;
        utf8)         val=$GEOMYS_UTF8 ;;
        styles)       val=$GEOMYS_STYLES ;;
        cache)        val=$GEOMYS_CACHE ;;
        clipboard)    val=$GEOMYS_CLIPBOARD ;;
        color)        val=$GEOMYS_COLOR ;;
        themes)       val=$GEOMYS_THEMES ;;
        download)     val=$GEOMYS_DOWNLOAD ;;
        html)         val=$GEOMYS_HTML ;;
        telnet)       val=$GEOMYS_TELNET ;;
        drag)         val=$GEOMYS_DRAG ;;
        applescript)  val=$GEOMYS_APPLESCRIPT ;;
    esac
    if [ "$val" = "ON" ]; then
        ENABLED="$ENABLED $feat"
    else
        DISABLED="$DISABLED $feat"
    fi
done

echo ""
echo "Build complete (v${VERSION_DISPLAY}, ${PRESET_LABEL} preset):"
echo "  Features:${ENABLED}"
[ -n "$DISABLED" ] && echo "  Disabled:${DISABLED}"
echo "  Windows: ${GEOMYS_MAX_WINDOWS} max"
[ "$GEOMYS_TALKIP" = "ON" ] && echo "  Network: talkip (TCP/IP over LocalTalk, no MacTCP)"
echo "  SIZE: ${SIZE_PREFERRED}KB preferred / ${SIZE_MINIMUM}KB minimum"
echo ""
echo "Artifacts:"
ls -la "$BUILD_DIR/${FILE_PREFIX}-${VERSION_DISPLAY}."* 2>/dev/null
[ -f "$ABOUT_OUT" ] && echo "  About Geomys included in disk image"
echo ""
echo "Full paths:"
for f in "$BUILD_DIR/${FILE_PREFIX}-${VERSION_DISPLAY}."*; do
    [ -f "$f" ] && echo "  $(readlink -f "$f")"
done

echo ""
echo "To deploy to HFS image:"
echo "  hmount diskimages/snow-sys608.img"
echo "  hmkdir :Geomys"
echo "  hcopy -m build/Geomys.bin ':Geomys:Geomys'"
echo "  hattrib -t APPL -c ${CREATOR_CODE} ':Geomys:Geomys'"
echo "  hcopy -r 'build/About Geomys' ':Geomys:About Geomys'"
echo "  hattrib -t ttro -c ttxt ':Geomys:About Geomys'"
echo "  humount"
