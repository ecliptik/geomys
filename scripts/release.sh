#!/bin/bash
# Create releases on Forgejo and GitHub with changelog and artifacts
#
# Prerequisites:
#   - jq: sudo apt install jq
#   - gh: sudo apt install gh (for GitHub releases)
#   - FORGEJO_TOKEN env var (create at Forgejo Settings > Applications)
#   - gh auth login (for GitHub)
#
# Usage:
#   ./scripts/release.sh              # Release current version from CMakeLists.txt
#   ./scripts/release.sh v0.1.0       # Release a specific tag
#   ./scripts/release.sh --hierarchical # Release current + all prior unreleased tags

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
# Forgejo host comes from origin: it's a private tailnet name and this
# repo is mirrored publicly, so it isn't written here.
FORGEJO_URL="${FORGEJO_URL:-https://$(git -C "$SCRIPT_DIR" remote get-url origin | sed -E \
    -e 's#^[a-z+]+://([^@/]+@)?([^/:]+).*#\2#' -e 's#^[^@/]+@([^:/]+):.*#\1#')}"
FORGEJO_REPO="${FORGEJO_REPO:-ecliptik/geomys}"
GITHUB_REPO="${GITHUB_REPO:-ecliptik/geomys}"
# talkip source for the 512Ke edition, pinned to a tag (override for testing,
# e.g. TALKIP_REF=a2b8c84). Cloned fresh, never the sibling ../talkip.
TALKIP_REPO="${TALKIP_REPO:-https://github.com/ecliptik/talkip.git}"
TALKIP_REF="${TALKIP_REF:-v0.1.0}"
TALKIP_SHA=""

# Extract changelog section for a given version (without the v prefix)
extract_changelog() {
    local ver="$1"
    # Extract lines between ## [ver] and the next ## [, stripping the header
    sed -n "/^## \[${ver}\]/,/^## \[/{/^## \[${ver}\]/d;/^## \[/d;p}" "$SCRIPT_DIR/CHANGELOG.md"
}

# Collect all release artifact files into RELEASE_FILES array
collect_artifacts() {
    local ver="$1"
    local build_dir="$SCRIPT_DIR/build"
    RELEASE_FILES=()
    for artifact in \
        "Geomys-${ver}.dsk" "Geomys-${ver}.hqx" "Geomys-${ver}.sit" \
        "Geomys-Lite-${ver}.dsk" "Geomys-Lite-${ver}.hqx" "Geomys-Lite-${ver}.sit" \
        "Geomys-Minimal-${ver}.dsk" "Geomys-Minimal-${ver}.hqx" "Geomys-Minimal-${ver}.sit" \
        "Geomys-512Ke-${ver}.dsk" "Geomys-512Ke-${ver}.hqx" "Geomys-512Ke-${ver}.sit"; do
        [ -f "$build_dir/$artifact" ] && RELEASE_FILES+=("$build_dir/$artifact")
    done
}

# Every download must carry the third-party notices; stop the release if one doesn't
check_notices() {
    local f tmp ok bad=0
    tmp=$(mktemp -d)
    tr '\n' '\r' < "$SCRIPT_DIR/THIRD-PARTY-NOTICES" > "$tmp/want"
    for f in "${RELEASE_FILES[@]}"; do
        rm -rf "$tmp/got" "$tmp/x"; mkdir "$tmp/x"; ok=1
        case "$f" in
            *.dsk) hmount "$f" >/dev/null && hcopy -r ":Third-Party Notices" "$tmp/got"; humount >/dev/null
                   cmp -s "$tmp/want" "$tmp/got" || ok=0 ;;
            *.sit) (cd "$tmp/x" && macunpack -3 "$f" >/dev/null 2>&1) || true
                   find "$tmp/x" -type f -exec cmp -s "$tmp/want" {} \; -print | grep -q . || ok=0 ;;
            *.hqx) head -c "$(stat -c %s "$tmp/want")" "$f" | tr '\n' '\r' | cmp -s - "$tmp/want" || ok=0 ;;
        esac
        [ $ok = 1 ] || { echo "Error: $(basename "$f") doesn't contain the third-party notices"; bad=1; }
    done
    rm -rf "$tmp"
    [ $bad = 0 ] && echo "  Third-party notices: in all ${#RELEASE_FILES[@]} files"
    return $bad
}

# Create a release on Forgejo
release_forgejo() {
    local tag="$1"
    local name="$2"
    local body="$3"

    if [ -z "$FORGEJO_TOKEN" ]; then
        echo "Warning: FORGEJO_TOKEN not set, skipping Forgejo release"
        return 0
    fi

    # Check if release already exists
    local existing
    existing=$(curl -s -o /dev/null -w "%{http_code}" \
        "$FORGEJO_URL/api/v1/repos/$FORGEJO_REPO/releases/tags/$tag" \
        -H "Authorization: token $FORGEJO_TOKEN")
    if [ "$existing" = "200" ]; then
        echo "  Forgejo release for $tag already exists, skipping"
        return 0
    fi

    echo "Creating Forgejo release for $tag..."
    local response
    response=$(curl -s -X POST "$FORGEJO_URL/api/v1/repos/$FORGEJO_REPO/releases" \
        -H "Authorization: token $FORGEJO_TOKEN" \
        -H "Content-Type: application/json" \
        -d "$(jq -n --arg tag "$tag" --arg name "$name" --arg body "$body" '{
            tag_name: $tag,
            name: $name,
            body: $body,
            draft: false,
            prerelease: false
        }')")

    local release_id
    release_id=$(echo "$response" | jq -r '.id // empty')
    if [ -z "$release_id" ]; then
        echo "Error creating Forgejo release: $response"
        return 1
    fi
    echo "  Created release ID: $release_id"

    # Upload artifacts
    for file in "${RELEASE_FILES[@]}"; do
        local filename
        filename=$(basename "$file")
        echo "  Uploading $filename..."
        curl -s -X POST \
            "$FORGEJO_URL/api/v1/repos/$FORGEJO_REPO/releases/$release_id/assets?name=$filename" \
            -H "Authorization: token $FORGEJO_TOKEN" \
            -H "Content-Type: application/octet-stream" \
            --data-binary @"$file" > /dev/null
    done
    echo "  Forgejo release complete: $FORGEJO_URL/$FORGEJO_REPO/releases/tag/$tag"
}

# Create a release on GitHub
release_github() {
    local tag="$1"
    local name="$2"
    local body="$3"

    if ! command -v gh >/dev/null 2>&1; then
        echo "Warning: gh CLI not installed, skipping GitHub release"
        return 0
    fi

    if ! gh auth status >/dev/null 2>&1; then
        echo "Warning: gh not authenticated, skipping GitHub release"
        return 0
    fi

    # Check if release already exists
    if gh release view "$tag" --repo "$GITHUB_REPO" >/dev/null 2>&1; then
        echo "  GitHub release for $tag already exists, skipping"
        return 0
    fi

    echo "Creating GitHub release for $tag..."

    # Ensure tags are pushed to GitHub
    if git remote get-url github >/dev/null 2>&1; then
        git push github "$tag" 2>/dev/null || true
    fi

    gh release create "$tag" \
        --repo "$GITHUB_REPO" \
        --title "$name" \
        --notes "$body" \
        "${RELEASE_FILES[@]}"

    echo "  GitHub release complete: https://github.com/$GITHUB_REPO/releases/tag/$tag"
}

# Clone talkip at TALKIP_REF into a fresh temp dir; sets TALKIP_SRC and TALKIP_SHA
fetch_talkip() {
    TALKIP_SRC=$(mktemp -d)
    echo "  Cloning talkip $TALKIP_REF from $TALKIP_REPO..."
    git clone --quiet "$TALKIP_REPO" "$TALKIP_SRC"
    if ! git -C "$TALKIP_SRC" -c advice.detachedHead=false checkout --quiet "$TALKIP_REF"; then
        echo "Error: talkip ref $TALKIP_REF not found in $TALKIP_REPO"
        rm -rf "$TALKIP_SRC"
        return 1
    fi
    TALKIP_SHA=$(git -C "$TALKIP_SRC" rev-parse --short HEAD)
    echo "  talkip $TALKIP_REF is $TALKIP_SHA"
}

# Build all presets plus the 512Ke edition (build.sh produces correctly-named artifacts)
build_all_presets() {
    local ver="$1"

    echo "Building all presets for $ver..."

    # Full preset → Geomys-{ver}.*
    echo "  Building full preset..."
    "$SCRIPT_DIR/scripts/build.sh" --clean --preset full

    # Lite preset → Geomys-Lite-{ver}.*
    echo "  Building lite preset..."
    "$SCRIPT_DIR/scripts/build.sh" --clean --preset lite

    # Minimal preset → Geomys-Minimal-{ver}.*
    echo "  Building minimal preset..."
    "$SCRIPT_DIR/scripts/build.sh" --clean --preset minimal

    # 512Ke edition: minimal linked against pinned talkip → Geomys-512Ke-{ver}.*
    echo "  Building 512Ke edition (minimal on talkip)..."
    fetch_talkip
    "$SCRIPT_DIR/scripts/build.sh" --clean --preset 512ke --talkip-dir "$TALKIP_SRC"
    rm -rf "$TALKIP_SRC"

    echo "  All presets built:"
    ls -la "$SCRIPT_DIR/build"/Geomys*-${ver}.* 2>/dev/null
}

# Update README.md download links to point to this version
update_readme_downloads() {
    local tag="$1"
    local ver="${tag#v}"
    local readme="$SCRIPT_DIR/README.md"

    if [ ! -f "$readme" ]; then
        echo "  Warning: README.md not found, skipping download link update"
        return 0
    fi

    if grep -q "releases/download/v" "$readme"; then
        # Rewrite version in existing GitHub download URLs.
        # Matches: /releases/download/vX.Y.Z/Geomys...-X.Y.Z.ext (incl. Geomys-512Ke)
        sed -i -E "s|releases/download/v[0-9]+\.[0-9]+\.[0-9]+/([A-Za-z0-9-]*)-[0-9]+\.[0-9]+\.[0-9]+\.|releases/download/${tag}/\1-${ver}.|g" "$readme"
        # For each row carrying an .hqx link but no .sit link, append a .sit
        # link pointing at the same versioned URL with a swapped extension.
        # The /[.sit]/! address makes this idempotent on re-run.
        sed -i -E '/\[\.sit\]/! s|\[\.hqx\]\(([^)]+)\.hqx\)|[.hqx](\1.hqx) \xc2\xb7 [.sit](\1.sit)|g' "$readme"
        echo "  Updated README.md download links to $tag"
    else
        echo "  Warning: No download links found in README.md"
    fi
}

# Release a single version
do_release() {
    local tag="$1"
    local ver="${tag#v}"

    echo "=== Releasing Geomys $tag ==="

    # Extract changelog
    local body
    body=$(extract_changelog "$ver")
    if [ -z "$body" ]; then
        echo "Warning: No changelog entry found for version $ver, using tag message"
        body="Release Geomys $tag"
    fi

    # Verify tag exists
    if ! git tag -l "$tag" | grep -q "$tag"; then
        echo "Error: Tag $tag does not exist"
        return 1
    fi

    # Build all presets if artifacts don't exist yet
    if [ ! -f "$SCRIPT_DIR/build/Geomys-${ver}.dsk" ]; then
        build_all_presets "$ver"
    fi

    # Collect all artifacts
    collect_artifacts "$ver"

    if [ ${#RELEASE_FILES[@]} -eq 0 ]; then
        echo "Warning: No artifacts found for $ver"
        echo "  Expected: Geomys-${ver}.dsk/.hqx/.sit, Geomys-Lite-${ver}.dsk/.hqx/.sit, Geomys-Minimal-${ver}.dsk/.hqx/.sit, Geomys-512Ke-${ver}.dsk/.hqx/.sit"
    else
        echo "  Artifacts: ${#RELEASE_FILES[@]} files"
        for f in "${RELEASE_FILES[@]}"; do echo "    $(basename "$f")"; done
        check_notices
    fi

    # Append preset descriptions to release body
    body="${body}

---

### Downloads

| Edition | Description | Memory |
|---------|-------------|--------|
| **Geomys** | All features — 3 windows, 256-color themes, Gopher+ | ~2560KB |
| **Geomys Lite** | Core browsing — 2 windows, favorites, monochrome | ~1024KB |
| **Geomys Minimal** | Only essentials — 1 window, smallest footprint | ~512KB |
| **Geomys 512Ke** | Minimal over LocalTalk with [talkip](https://github.com/ecliptik/talkip) ${TALKIP_REF}${TALKIP_SHA:+ (${TALKIP_SHA})} — no MacTCP or INIT needed | 512K Mac |

Each edition ships in three formats — pick whichever suits your transfer path:
- **.dsk** — 800K floppy disk image; mount in an emulator or write to a real floppy
- **.hqx** — BinHex archive; safe for email, BBS, and text-only channels
- **.sit** — StuffIt 1.5.1 archive; expand with StuffIt Expander on the Mac

On a 512Ke, talkip's TalkIP Driver INIT with Geomys Minimal is an alternative to the 512Ke edition.

See [BUILD.md](https://github.com/$GITHUB_REPO/blob/main/docs/BUILD.md) for custom build options."

    local name="Geomys $tag"
    release_forgejo "$tag" "$name" "$body"
    release_github "$tag" "$name" "$body"
    update_readme_downloads "$tag"
    echo ""
}

# Check for existing releases on Forgejo
forgejo_release_exists() {
    local tag="$1"
    if [ -z "$FORGEJO_TOKEN" ]; then
        return 1
    fi
    local status
    status=$(curl -s -o /dev/null -w "%{http_code}" \
        "$FORGEJO_URL/api/v1/repos/$FORGEJO_REPO/releases/tags/$tag" \
        -H "Authorization: token $FORGEJO_TOKEN")
    [ "$status" = "200" ]
}

# Check for existing releases on GitHub
github_release_exists() {
    local tag="$1"
    if ! command -v gh >/dev/null 2>&1; then
        return 1
    fi
    gh release view "$tag" --repo "$GITHUB_REPO" >/dev/null 2>&1
}

# Main
if [ "$1" = "--hierarchical" ]; then
    # Release all tags that don't have releases yet
    echo "Checking for unreleased tags..."
    for tag in $(git tag -l 'v*' --sort=version:refname); do
        local_forgejo=$(forgejo_release_exists "$tag" && echo "yes" || echo "no")
        local_github=$(github_release_exists "$tag" && echo "yes" || echo "no")
        if [ "$local_forgejo" = "yes" ] && [ "$local_github" = "yes" ]; then
            echo "  $tag: already released on all platforms, skipping"
        else
            [ "$local_forgejo" = "yes" ] && echo "  $tag: already on Forgejo"
            [ "$local_github" = "yes" ] && echo "  $tag: already on GitHub"
            do_release "$tag"
        fi
    done
elif [ -n "$1" ]; then
    # Release specific tag
    do_release "$1"
else
    # Release current version from CMakeLists.txt
    VERSION=$(grep -oP 'project\(Geomys VERSION \K[0-9]+\.[0-9]+\.[0-9]+' "$SCRIPT_DIR/CMakeLists.txt")
    if [ -z "$VERSION" ]; then
        echo "Error: Could not read version from CMakeLists.txt"
        exit 1
    fi
    do_release "v$VERSION"
fi
