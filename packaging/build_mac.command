#!/bin/bash
# Builds OVT (AU + VST3, universal), signs it, installs it for the current user and runs auval.
# Double-click in Finder or run:  bash packaging/build_mac.command [--dry-run]
#
# Environment (all optional):
#   OVT_APP_SIGN_ID   "Developer ID Application: ..." (default: ad-hoc signature)
#   JUCE_DIR         existing JUCE 9 checkout (default: the build downloads JUCE 9.0.7)
#   OVT_BUILD_VERSION       version number of this build, e.g. 1.0.1 (default: from CMakeLists.txt). Raise it for every
#                    build you hand out or install over an older one: Logic caches plug-ins by version.
#   OVT_ARCHS         architectures, default "arm64;x86_64" (universal); "arm64" if the SDK cannot build Intel
#   OVT_BUILD_DIR     build folder (default: <project>/build-mac)
#   OVT_JOBS          parallel compile jobs
#   OVT_YES=1         answer questions with yes
#   OVT_SKIP_INSTALL=1  build and sign only
#   OVT_DRY_RUN=1     only show what would happen (same as --dry-run)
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

BUILD_DIR="${OVT_BUILD_DIR:-$ROOT/build-mac}"
LOG="$BUILD_DIR/build.log"
CMAKE_MIN="3.22"
CMAKE_GET="4.5.2"
CMAKE_SHA256="55d0cc30ab949dfa074a84cce5b90b45554ed035e032cd6470bc8dae09e86778"
PLUGIN_DIR="$HOME/Library/Audio/Plug-Ins"
ARCHS="${OVT_ARCHS:-arm64;x86_64}"
STAGE="start"

on_exit() {
    local code=$?
    if [ "$code" -ne 0 ]; then
        printf '\nStopped at step: %s\n' "$STAGE" >&2
        if [ -f "$LOG" ]; then printf 'Full log: %s\n' "$LOG" >&2; fi
    fi
    pause_if_interactive
    exit "$code"
}
trap on_exit EXIT

# version_ge a b: true if version a >= version b (numeric, up to three parts)
version_ge() {
    local a1 a2 a3 b1 b2 b3
    IFS=. read -r a1 a2 a3 <<< "$1"
    IFS=. read -r b1 b2 b3 <<< "$2"
    a1=${a1:-0}; a2=${a2:-0}; a3=${a3:-0}; b1=${b1:-0}; b2=${b2:-0}; b3=${b3:-0}
    a3=${a3%%[!0-9]*}; b3=${b3%%[!0-9]*}
    [ "$a1" -ne "$b1" ] && { [ "$a1" -gt "$b1" ]; return; }
    [ "$a2" -ne "$b2" ] && { [ "$a2" -gt "$b2" ]; return; }
    [ "${a3:-0}" -ge "${b3:-0}" ]
}

check_developer_tools() {
    STAGE="Checking the developer tools"
    step "$STAGE"
    if ! xcode-select -p >/dev/null 2>&1; then
        say "The Apple developer tools are missing (free, from Apple)."
        say "How to install them:"
        say "  1. A window will open in a moment. Click \"Install\" there."
        say "     (If not: open the \"Terminal\" program and type:  xcode-select --install )"
        say "  2. Wait until the installation has finished."
        say "  3. Start this script again."
        run xcode-select --install || true
        die "The Apple Command Line Tools are not installed."
    fi
    if ! xcrun clang++ --version >/dev/null 2>&1; then
        die "The Apple compiler does not start. If Xcode is installed: open Xcode once and accept the
licence (or in Terminal:  sudo xcodebuild -license accept ). Otherwise:  xcode-select --install"
    fi
    local clang_major sdk
    clang_major="$(xcrun clang++ --version | sed -n 's/.*clang version \([0-9][0-9]*\).*/\1/p' | head -n 1)"
    sdk="$(xcrun --sdk macosx --show-sdk-version 2>/dev/null || true)"
    [ -n "$sdk" ] || die "No macOS SDK found. Please reinstall the Command Line Tools."
    version_ge "$sdk" "11.1" || die "The macOS SDK $sdk is too old (JUCE 9 needs 11.1 or newer). Please update macOS and the developer tools."
    if [ -n "$clang_major" ] && [ "$clang_major" -lt 14 ]; then
        warn "Apple clang $clang_major is old. If the build fails, update the developer tools (version 14 or newer)."
    fi
    say "Found: $(xcode-select -p) (SDK $sdk)"
    case "$(xcode-select -p)" in
        *CommandLineTools*)
            say "Only the Command Line Tools are active. That should be enough for AU and VST3."
            say "If the build fails anyway: install Xcode from the App Store, open it once,"
            say "then in Terminal:  sudo xcode-select -s /Applications/Xcode.app" ;;
    esac
    command -v make >/dev/null 2>&1 || die "\"make\" is missing. Please reinstall the Command Line Tools."
}

cmake_ok() {
    local v
    [ -x "$1" ] || return 1
    v="$("$1" --version 2>/dev/null | sed -n 's/^cmake version \([0-9][0-9.]*\).*/\1/p' | head -n 1)"
    [ -n "$v" ] && version_ge "$v" "$CMAKE_MIN"
}

find_cmake() {
    STAGE="Looking for CMake"
    step "$STAGE"
    local local_cmake="$BUILD_DIR/tools/cmake-$CMAKE_GET-macos-universal/CMake.app/Contents/bin/cmake"
    local candidate
    for candidate in "$(command -v cmake || true)" "/Applications/CMake.app/Contents/bin/cmake" \
                     "/opt/homebrew/bin/cmake" "/usr/local/bin/cmake" "$local_cmake"; do
        if [ -n "$candidate" ] && cmake_ok "$candidate"; then
            CMAKE="$candidate"
            say "Found: $CMAKE"
            return 0
        fi
    done

    local url="https://github.com/Kitware/CMake/releases/download/v$CMAKE_GET/cmake-$CMAKE_GET-macos-universal.tar.gz"
    say "CMake (version $CMAKE_MIN or newer) is not installed."
    say "I can download the official CMake $CMAKE_GET into the project folder only (nothing is installed system-wide)."
    confirm "Download it now?" || die "CMake is required. Either answer the question with Y or install CMake from
https://cmake.org/download/ (macOS .dmg file, drag CMake into \"Applications\")."
    run mkdir -p "$BUILD_DIR/tools"
    local archive="$BUILD_DIR/tools/cmake.tar.gz"
    run curl --fail --location --retry 3 --output "$archive" "$url"
    if [ "$DRY_RUN" != "1" ]; then
        local sum
        sum="$(shasum -a 256 "$archive" | awk '{print $1}')"
        [ "$sum" = "$CMAKE_SHA256" ] || { rm -f "$archive"; die "The checksum of the CMake download does not match. Please try again."; }
    fi
    run tar -xzf "$archive" -C "$BUILD_DIR/tools"
    run rm -f "$archive"
    CMAKE="$local_cmake"
    [ "$DRY_RUN" = "1" ] || cmake_ok "$CMAKE" || die "The downloaded CMake does not start."
}

build() {
    STAGE="Preparing the project"
    step "$STAGE"
    [ -f "$ROOT/CMakeLists.txt" ] || die "CMakeLists.txt is missing in $ROOT. Is the project folder complete?"
    local args
    args=(-S "$ROOT" -B "$BUILD_DIR" -G "Unix Makefiles"
          -DCMAKE_BUILD_TYPE=Release "-DCMAKE_OSX_ARCHITECTURES=$ARCHS"
          "-DCMAKE_PROJECT_OVT_INCLUDE=$SCRIPT_DIR/version.cmake" "-DOVT_BUILD_VERSION=${OVT_BUILD_VERSION:-}")
    if [ -n "${JUCE_DIR:-}" ]; then
        args[${#args[@]}]="-DJUCE_DIR=$JUCE_DIR"
    else
        command -v git >/dev/null 2>&1 || die "\"git\" is missing. Please reinstall the Command Line Tools."
        say "The first time, JUCE 9.0.7 is downloaded (needs an internet connection)."
    fi

    # A cache written for another source folder (project moved or renamed) cannot be reused.
    if [ -f "$BUILD_DIR/CMakeCache.txt" ] && ! grep -qxF "CMAKE_HOME_DIRECTORY:INTERNAL=$ROOT" "$BUILD_DIR/CMakeCache.txt"; then
        say "The project folder was moved: the old build cache is discarded."
        run rm -rf "$BUILD_DIR/CMakeCache.txt" "$BUILD_DIR/CMakeFiles" "$BUILD_DIR/_deps"
    fi
    run_logged "$CMAKE" "${args[@]}"

    local ncpu mem_gb jobs
    ncpu="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
    mem_gb=$(( $(sysctl -n hw.memsize 2>/dev/null || echo 8589934592) / 1073741824 ))
    jobs=$(( mem_gb / 2 ))
    [ "$jobs" -gt "$ncpu" ] && jobs="$ncpu"
    [ "$jobs" -lt 1 ] && jobs=1
    jobs="${OVT_JOBS:-$jobs}"

    STAGE="Building (takes a few minutes the first time)"
    step "$STAGE"
    run_logged "$CMAKE" --build "$BUILD_DIR" --config Release --parallel "$jobs" \
        --target OVT_AU OVT_VST3 OVTMIDI_AU OVTMIDI_VST3 OVTKey_AU OVTKey_VST3
}

run_logged() {
    if [ "$DRY_RUN" = "1" ]; then
        run "$@"
    else
        "$@" 2>&1 | tee -a "$LOG"
    fi
}

# install_one <bundle file name> <destination folder>
install_one() {
    local src dst="$2/$1"
    src="$(find_bundle "$BUILD_DIR" "$1")" || die "$1 was not built. See the log."
    local exe="$src/Contents/MacOS/${1%.*}"
    if [ "$DRY_RUN" != "1" ]; then
        local archs
        archs="$(lipo -archs "$exe")" || die "The program file in $1 cannot be read."
        local want
        for want in ${ARCHS//;/ }; do
            case " $archs " in *" $want "*) ;; *) die "$1 contains no code for $want (only: $archs)." ;; esac
        done
    fi
    if [ "${OVT_SKIP_INSTALL:-0}" = "1" ]; then
        add_notices "$src"
        sign_bundle "$src"
        return 0
    fi
    run mkdir -p "$2"
    run rm -rf "$dst"
    run ditto "$src" "$dst"
    run xattr -dr com.apple.quarantine "$dst" || true
    add_notices "$dst"
    sign_bundle "$dst"
    say "Installed: $dst"
}

install_all() {
    STAGE="Signing and installing"
    step "$STAGE"
    if [ -z "${OVT_APP_SIGN_ID:-}" ]; then
        say "Signature: ad hoc (enough for this Mac, not for passing on)."
    fi
    local name
    for name in "${PRODUCTS[@]}"; do
        install_one "$name.component" "$PLUGIN_DIR/Components"
        install_one "$name.vst3" "$PLUGIN_DIR/VST3"
        if [ -e "/Library/Audio/Plug-Ins/Components/$name.component" ] || [ -e "/Library/Audio/Plug-Ins/VST3/$name.vst3" ]; then
            warn "There is also a system-wide copy of \"$name\" in /Library/Audio/Plug-Ins (for example from the .pkg). Please keep only one."
        fi
    done
}

validate() {
    STAGE="Audio Unit validation (auval)"
    step "$STAGE"
    run killall -9 AudioComponentRegistrar 2>/dev/null || true
    run rm -rf "$HOME/Library/Caches/AudioUnitCache" "$HOME/Library/Caches/com.apple.audiounits.cache"
    command -v auval >/dev/null 2>&1 || die "auval was not found (it is normally part of macOS)."
    local spec type code out failed=0
    for spec in "aufx Ovt1" "aumf Ovt2" "aufx Ovt3"; do
        type="${spec% *}"; code="${spec#* }"
        out="$BUILD_DIR/auval-$code.log"
        if [ "$DRY_RUN" = "1" ]; then
            run auval -v "$type" "$code" OpVt
        elif auval -v "$type" "$code" OpVt >"$out" 2>&1 || { sleep 5; auval -v "$type" "$code" OpVt >"$out" 2>&1; }; then
            say "auval $type $code OpVt: PASSED"
            if grep -q "WARNING" "$out"; then warn "auval reports warnings, see $out"; fi
        else
            tail -n 25 "$out"
            warn "auval $type $code OpVt: FAILED (log: $out)"
            failed=1
        fi
    done
    [ "$failed" = "0" ] || die "The Audio Unit validation failed. Restart the Mac once and run the script
again. If it still fails, please report it with the auval logs."
}

require_macos
say "OVT: build and install"
[ "$DRY_RUN" = "1" ] && say "(Dry run: nothing will be changed)"
check_developer_tools
if [ "$DRY_RUN" != "1" ]; then
    mkdir -p "$BUILD_DIR"
    : > "$LOG"
fi
find_cmake
build
install_all
if [ "${OVT_SKIP_INSTALL:-0}" != "1" ]; then
    validate
    if pgrep -x "Logic Pro" >/dev/null 2>&1 || pgrep -x "Live" >/dev/null 2>&1; then
        warn "Logic Pro or Ableton Live is still running: please quit and start it again."
    fi
fi
STAGE="done"
step "Done."
say "Logic Pro:    \"OVT\": under audio effects -> Audio Units -> Open Vocal Tune"
say "              \"OVT MIDI\": only in the instrument slot -> MIDI-controlled effects (vocal via side chain)"
say "              \"OVT Key\": under audio effects, on the track with the beat (finds the key)"
say "Ableton Live: Settings -> Plug-Ins -> rescan (switch on VST3 or Audio Units)"
say "Manual:       docs/MANUAL.md"
