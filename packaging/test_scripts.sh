#!/bin/bash
# Smoke test for the macOS scripts on any machine: stubbed Apple tools, dry run, temporary HOME.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/ovt-scripttest.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT
STUB="$TMP/stub bin"
PROJ="$TMP/my project"
mkdir -p "$STUB" "$PROJ" "$TMP/home dir/Library/Audio/Plug-Ins/VST3/OVT.vst3"
cp -R "$SCRIPT_DIR" "$PROJ/packaging"
echo 'project(OVT VERSION 1.2.3)' > "$PROJ/CMakeLists.txt"

# shellcheck disable=SC2016  # stub bodies must expand when the stub runs, not here
stub() { printf '#!/bin/bash\n%s\n' "$2" > "$STUB/$1"; chmod +x "$STUB/$1"; }
stub uname 'echo Darwin'
# shellcheck disable=SC2016
stub xcode-select 'echo "${STUB_DEVDIR:-/Library/Developer/CommandLineTools}"; exit "${STUB_NOTOOLS:-0}"'
stub xcrun 'case "$*" in *--show-sdk-version*) echo 15.2 ;; *--version*) echo "Apple clang version 16.0.0" ;; esac'
# shellcheck disable=SC2016
stub cmake 'echo "cmake version ${STUB_CMAKE:-3.30.1}"'
stub make 'exit 0'
stub git 'exit 0'
stub sysctl 'case "$*" in *ncpu*) echo 8 ;; *) echo 17179869184 ;; esac'
stub pgrep 'exit 1'
stub pkgbuild 'exit 0'
stub productbuild 'exit 0'
stub auval 'exit 0'

fails=0
# check <label> <expected exit code> <text that must appear> <command...>
check() {
    local label="$1" want="$2" text="$3" got=0 out
    shift 3
    out="$(env PATH="$STUB:$PATH" HOME="$TMP/home dir" OVT_NONINTERACTIVE=1 "$@" 2>&1 </dev/null)" || got=$?
    if [ "$got" = "$want" ] && grep -qF -- "$text" <<< "$out"; then
        echo "ok    $label"
    else
        echo "FAIL  $label (exit $got, wanted $want, text '$text')"
        printf '%s\n' "$out" | tail -n 15
        fails=$(( fails + 1 ))
    fi
}

check "build dry run"       0 "auval -v aumf Ovt2 OpVt" bash "$PROJ/packaging/build_mac.command" --dry-run
check "key plugin built"    0 "OVTKey_AU OVTKey_VST3" bash "$PROJ/packaging/build_mac.command" --dry-run
check "key plugin auval"    0 "auval -v aufx Ovt3 OpVt" bash "$PROJ/packaging/build_mac.command" --dry-run
check "universal flags"     0 'arm64\;x86_64' bash "$PROJ/packaging/build_mac.command" --dry-run
check "arm64 only"          0 "CMAKE_OSX_ARCHITECTURES=arm64 " env OVT_ARCHS=arm64 bash "$PROJ/packaging/build_mac.command" --dry-run
check "developer id"        0 "options runtime" env OVT_APP_SIGN_ID="Developer ID Application: X" bash "$PROJ/packaging/build_mac.command" --dry-run
check "no tools"            1 "xcode-select --install" env STUB_NOTOOLS=2 bash "$PROJ/packaging/build_mac.command" --dry-run
if [ ! -x /Applications/CMake.app/Contents/bin/cmake ] && [ ! -x /usr/local/bin/cmake ] && [ ! -x /opt/homebrew/bin/cmake ]; then
    check "old cmake, no tty" 1 "CMake is required" env STUB_CMAKE=3.10.0 bash "$PROJ/packaging/build_mac.command" --dry-run
fi
check "old cmake, accepted" 0 "" env STUB_CMAKE=3.10.0 OVT_YES=1 bash "$PROJ/packaging/build_mac.command" --dry-run
check "pkg dry run"         0 "OVT-1.2.3.pkg" bash "$PROJ/packaging/make_pkg.sh" --dry-run
check "version override"    0 "OVT_BUILD_VERSION=1.0.7" env OVT_BUILD_VERSION=1.0.7 bash "$PROJ/packaging/build_mac.command" --dry-run
mkdir -p "$PROJ/build-mac"
printf 'CMAKE_OSX_DEPLOYMENT_TARGET:STRING=11.0\nOVT_BUILD_VERSION:UNINITIALIZED=1.0.9\n' > "$PROJ/build-mac/CMakeCache.txt"
check "pkg min macOS"       0 "macOS 11.0 or newer" bash "$PROJ/packaging/make_pkg.sh" --dry-run
check "pkg built version"   0 "OVT-1.0.9.pkg" bash "$PROJ/packaging/make_pkg.sh" --dry-run
rm "$PROJ/build-mac/CMakeCache.txt"
check "pkg gatekeeper note" 0 "NOT notarised" bash "$PROJ/packaging/make_pkg.sh" --dry-run
check "pkg has key plugin"  0 "OVT\\ Key.component" bash "$PROJ/packaging/make_pkg.sh" --dry-run
check "pkg notary needs id" 1 "OVT_INSTALLER_SIGN_ID" env OVT_NOTARY_PROFILE=p bash "$PROJ/packaging/make_pkg.sh" --dry-run
check "pkg notarised"       0 "stapler staple" env OVT_NOTARY_PROFILE=p OVT_APP_SIGN_ID=a OVT_INSTALLER_SIGN_ID=i bash "$PROJ/packaging/make_pkg.sh" --dry-run
check "uninstall dry run"   0 "OVT.vst3" env OVT_YES=1 bash "$PROJ/packaging/uninstall_mac.command" --dry-run
check "uninstall declined"  0 "Cancelled" bash "$PROJ/packaging/uninstall_mac.command" --dry-run

# result <label> <0 = passed>
result() {
    if [ "$2" = "0" ]; then echo "ok    $1"; else echo "FAIL  $1"; fails=$(( fails + 1 )); fi
}

# notices_first <script>: every bundle gets all three notices, and gets them before its signature.
notices_first() {
    env PATH="$STUB:$PATH" HOME="$TMP/home dir" OVT_NONINTERACTIVE=1 bash "$PROJ/packaging/$1" --dry-run 2>/dev/null </dev/null | awk '
        /^\[dry run\] cp .*OFL\.txt/        { ofl = 1 }
        /^\[dry run\] cp .*THIRD_PARTY\.md/ { third = 1 }
        /^\[dry run\] cp .*NOTICES\.txt/    { texts = 1 }
        /^\[dry run\] codesign --force/    { signed++; if (!ofl || !third || !texts) bad = 1; ofl = third = texts = 0 }
        END { exit (bad || signed != 6) }'
}
for script in build_mac.command make_pkg.sh; do
    got=0; notices_first "$script" || got=1
    result "notices in all 6 bundles before signing: $script" "$got"
done

# For real: the files arrive complete, and a missing one stops the packaging.
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
bundle="$TMP/a bundle.vst3"
got=0
# shellcheck source=packaging/lib.sh
( . "$SCRIPT_DIR/lib.sh"; DRY_RUN=0; add_notices "$bundle" ) || got=1
cmp -s "$REPO/plugin/ui/assets/OFL.txt" "$bundle/Contents/Resources/OFL.txt" || got=1
cmp -s "$REPO/THIRD_PARTY.md" "$bundle/Contents/Resources/THIRD_PARTY.md" || got=1
cmp -s "$REPO/packaging/NOTICES.txt" "$bundle/Contents/Resources/NOTICES.txt" || got=1
result "notices copied" "$got"
got=0
# shellcheck source=packaging/lib.sh
if ( . "$PROJ/packaging/lib.sh"; DRY_RUN=0; add_notices "$bundle" ) >/dev/null 2>&1; then got=1; fi
result "missing notice is an error" "$got"

# OFL.txt has the licence and names every embedded font; both files of a font family may share one copyright line.
got=0
ofl="$(tr -d ' \r' < "$REPO/plugin/ui/assets/OFL.txt")"
grep -q "SILOPENFONTLICENSEVersion1.1" <<< "$ofl" || got=1
for font in "$REPO"/plugin/ui/assets/*.ttf "$REPO"/plugin/ui/assets/*.otf; do
    [ -e "$font" ] || continue
    name="$(basename "${font%.*}" | tr -d ' -')"
    grep -qF "$name" <<< "$ofl" || { echo "      not in OFL.txt: $name"; got=1; }
done
result "every embedded font is in OFL.txt" "$got"

# NOTICES.txt has a text for everything the overview lists as contained, and is current if the JUCE sources are at hand.
got=0
for name in "VST 3 SDK" AudioUnitSDK SheenBidi HarfBuzz zlib libpng "Independent JPEG Group" libwebp LunaSVG PlutoVG \
            "FreeType Project LICENSE" stb_truetype FLAC libogg libvorbis Opus opusfile libopusenc; do
    grep -qF "$name" "$REPO/packaging/NOTICES.txt" || { echo "      not in NOTICES.txt: $name"; got=1; }
done
result "licence texts of all components" "$got"
juce="${JUCE_DIR:-$REPO/external/JUCE}"
if [ -d "$juce/modules" ]; then
    got=0
    bash "$SCRIPT_DIR/make_notices.sh" "$juce" | tr -d '\r' | cmp -s - "$REPO/packaging/NOTICES.txt" || got=1
    result "NOTICES.txt is current" "$got"
else
    echo "skip  NOTICES.txt is current (no JUCE sources: set JUCE_DIR)"
fi

[ "$fails" -eq 0 ] || { echo "$fails check(s) failed"; exit 1; }
echo "all script checks passed"
