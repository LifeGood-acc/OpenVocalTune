#!/bin/bash
# Creates dist/OVT-<version>.pkg from an existing build (run build_mac.command first).
#   bash packaging/make_pkg.sh [--dry-run]
#
# Environment (all optional):
#   OVT_APP_SIGN_ID        "Developer ID Application: Name (TEAMID)"  signs the plug-ins
#   OVT_INSTALLER_SIGN_ID  "Developer ID Installer: Name (TEAMID)"    signs the package
#   OVT_NOTARY_PROFILE     keychain profile made with: xcrun notarytool store-credentials <profile>
#   OVT_BUILD_DIR, OVT_DIST_DIR
#   OVT_BUILD_VERSION     package version; default: the OVT_BUILD_VERSION the build used, else CMakeLists.txt
#   OVT_MIN_MACOS   oldest macOS the installer accepts; default: the deployment target of the build
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=packaging/lib.sh
. "$SCRIPT_DIR/lib.sh"

for arg in "$@"; do
    case "$arg" in
        --dry-run) DRY_RUN=1 ;;
        *) die "Unknown option: $arg" ;;
    esac
done
require_macos
command -v pkgbuild >/dev/null 2>&1 || die "pkgbuild is missing (part of macOS or the Command Line Tools)."
command -v productbuild >/dev/null 2>&1 || die "productbuild is missing."

BUILD_DIR="${OVT_BUILD_DIR:-$ROOT/build-mac}"
DIST_DIR="${OVT_DIST_DIR:-$ROOT/dist}"
CACHE="$BUILD_DIR/CMakeCache.txt"

# cache_value <name>: value of a CMake cache entry of the build, empty if absent
cache_value() {
    [ -f "$CACHE" ] || return 0
    sed -n "s/^$1:[A-Z]*=//p" "$CACHE" | head -n 1
}

VERSION="${OVT_BUILD_VERSION:-$(cache_value OVT_BUILD_VERSION)}"
if [ -z "$VERSION" ] && [ -f "$ROOT/CMakeLists.txt" ]; then
    VERSION="$(sed -n 's/^[[:space:]]*project[[:space:]]*(.*VERSION[[:space:]][[:space:]]*\([0-9][0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -n 1)"
fi
[ -n "$VERSION" ] || die "Version number not found. Please set OVT_BUILD_VERSION, for example OVT_BUILD_VERSION=1.0.0"

MIN_MACOS="${OVT_MIN_MACOS:-$(cache_value CMAKE_OSX_DEPLOYMENT_TARGET)}"
if [ -z "$MIN_MACOS" ]; then
    [ "$DRY_RUN" = "1" ] || die "Minimum macOS version not found (no build cache in $BUILD_DIR). Please set OVT_MIN_MACOS."
    MIN_MACOS="10.13"
fi

if [ -n "${OVT_NOTARY_PROFILE:-}" ]; then
    [ -n "${OVT_APP_SIGN_ID:-}" ] && [ -n "${OVT_INSTALLER_SIGN_ID:-}" ] \
        || die "Notarisation needs OVT_APP_SIGN_ID and OVT_INSTALLER_SIGN_ID."
    xcrun -f notarytool >/dev/null 2>&1 || die "notarytool not found: install current Command Line Tools or Xcode."
    xcrun -f stapler >/dev/null 2>&1 || die "stapler not found: install Xcode."
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/ovt-pkg.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# component <id suffix> <extension> <install folder>
component() {
    local root="$WORK/root-$1" plist="$WORK/$1.plist" name src index=0
    mkdir -p "$root" "$WORK/pkgs"
    for name in "${PRODUCTS[@]}"; do
        src="$(find_bundle "$BUILD_DIR" "$name.$2")" || die "$name.$2 not found. Run build_mac.command first."
        run ditto "$src" "$root/$name.$2"
        add_notices "$root/$name.$2"
        sign_bundle "$root/$name.$2"
    done
    # Without this the macOS installer may "relocate" the update onto another copy of the bundle.
    run pkgbuild --analyze --root "$root" "$plist"
    while [ "$index" -lt "${#PRODUCTS[@]}" ]; do
        run plutil -replace "$index.BundleIsRelocatable" -bool NO "$plist"
        index=$(( index + 1 ))
    done
    run pkgbuild --root "$root" --component-plist "$plist" --scripts "$WORK/scripts" \
        --identifier "io.github.lifegood-acc.ovt.pkg.$1" --version "$VERSION" \
        --install-location "$3" "$WORK/pkgs/$1.pkg"
}

mkdir -p "$WORK/scripts"
cat > "$WORK/scripts/postinstall" <<'POST'
#!/bin/bash
killall -9 AudioComponentRegistrar 2>/dev/null || true
exit 0
POST
chmod +x "$WORK/scripts/postinstall"

step "Building the component packages (version $VERSION)"
component au component "/Library/Audio/Plug-Ins/Components"
component vst3 vst3 "/Library/Audio/Plug-Ins/VST3"

cat > "$WORK/distribution.xml" <<XML
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="1">
    <title>OVT $VERSION</title>
    <options customize="allow" require-scripts="false" hostArchitectures="arm64,x86_64"/>
    <domains enable_localSystem="true"/>
    <volume-check>
        <allowed-os-versions>
            <os-version min="$MIN_MACOS"/>
        </allowed-os-versions>
    </volume-check>
    <choices-outline>
        <line choice="au"/>
        <line choice="vst3"/>
    </choices-outline>
    <choice id="au" title="Audio Unit (Logic Pro, Ableton Live)">
        <pkg-ref id="io.github.lifegood-acc.ovt.pkg.au"/>
    </choice>
    <choice id="vst3" title="VST3 (Ableton Live and others)">
        <pkg-ref id="io.github.lifegood-acc.ovt.pkg.vst3"/>
    </choice>
    <pkg-ref id="io.github.lifegood-acc.ovt.pkg.au" version="$VERSION">au.pkg</pkg-ref>
    <pkg-ref id="io.github.lifegood-acc.ovt.pkg.vst3" version="$VERSION">vst3.pkg</pkg-ref>
</installer-gui-script>
XML

step "Building the installer (macOS $MIN_MACOS or newer)"
OUT="$DIST_DIR/OVT-$VERSION.pkg"
run mkdir -p "$DIST_DIR"
sign_args=()
if [ -n "${OVT_INSTALLER_SIGN_ID:-}" ]; then
    sign_args=(--sign "$OVT_INSTALLER_SIGN_ID" --timestamp)
fi
run productbuild --distribution "$WORK/distribution.xml" --package-path "$WORK/pkgs" \
    ${sign_args[@]+"${sign_args[@]}"} "$OUT"

if [ -n "${OVT_NOTARY_PROFILE:-}" ]; then
    step "Notarisation by Apple (can take a few minutes)"
    run xcrun notarytool submit "$OUT" --keychain-profile "$OVT_NOTARY_PROFILE" --wait
    run xcrun stapler staple "$OUT"
    run xcrun stapler validate "$OUT"
    say "Done, signed and notarised: $OUT"
else
    say "Done: $OUT"
    cat <<'NOTE'

About Gatekeeper: this package is NOT notarised. On another Mac, macOS blocks it at first after
it has been downloaded. The recipient has to allow it deliberately:
  double-click (gets blocked) -> System Settings -> Privacy & Security -> "Open Anyway".
Only do that with packages whose origin you know. Passing it on without this hurdle needs a (paid)
Apple Developer Program membership, Developer ID certificates and notarisation
(OVT_APP_SIGN_ID, OVT_INSTALLER_SIGN_ID, OVT_NOTARY_PROFILE).
NOTE
fi
