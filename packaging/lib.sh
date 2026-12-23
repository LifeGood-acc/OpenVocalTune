# shellcheck shell=bash
# Shared helpers for the macOS scripts. Sourced, not executed. Must stay bash 3.2 compatible.

# shellcheck disable=SC2034  # used by the scripts that source this file
PRODUCTS=("OVT" "OVT MIDI" "OVT Key")

# Licence notices that have to travel with every copy of a plug-in. NOTICES.txt is made by make_notices.sh.
SOURCE_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
NOTICES=("$SOURCE_ROOT/LICENSE" "$SOURCE_ROOT/plugin/ui/assets/OFL.txt" "$SOURCE_ROOT/THIRD_PARTY.md" "$SOURCE_ROOT/packaging/NOTICES.txt")

DRY_RUN="${OVT_DRY_RUN:-0}"

say()  { printf '%s\n' "$*"; }
step() { printf '\n==> %s\n' "$*"; }
warn() { printf 'NOTE: %s\n' "$*" >&2; }
die()  { printf '\nERROR: %s\n' "$*" >&2; exit 1; }

# Run a command, or only show it in dry-run mode.
run() {
    if [ "$DRY_RUN" = "1" ]; then
        printf '[dry run]'
        printf ' %q' "$@"
        printf '\n'
    else
        "$@"
    fi
}

require_macos() {
    [ "$(uname -s)" = "Darwin" ] || die "This script only runs on macOS."
}

# find_bundle <search dir> <bundle file name>: prints the path of a built bundle.
find_bundle() {
    local found
    if [ "$DRY_RUN" = "1" ]; then
        printf '%s/%s\n' "$1" "$2"
        return 0
    fi
    found="$(find "$1" -type d -name "$2" -path '*_artefacts/*' -prune -print 2>/dev/null | head -n 1)" || true
    [ -n "$found" ] || return 1
    printf '%s\n' "$found"
}

# add_notices <bundle>: puts the licence notices inside. Call it before signing. Also used for Linux and Windows.
add_notices() {
    local notice
    run mkdir -p "$1/Contents/Resources"
    for notice in "${NOTICES[@]}"; do
        run cp "$notice" "$1/Contents/Resources/" || die "Licence notice missing: $notice"
    done
}

# sign_bundle <bundle>: ad-hoc unless OVT_APP_SIGN_ID names a "Developer ID Application" identity.
sign_bundle() {
    local id="${OVT_APP_SIGN_ID:--}"
    if [ "$id" = "-" ]; then
        run codesign --force --sign - "$1"
    else
        run codesign --force --options runtime --timestamp --sign "$id" "$1"
    fi
    run codesign --verify --strict "$1"
}

# Keeps a double-clicked Terminal window readable.
pause_if_interactive() {
    if [ -t 0 ] && [ "${OVT_NONINTERACTIVE:-0}" != "1" ]; then
        printf '\nPress Return to close. '
        read -r _ || true
    fi
}

# confirm <question>: yes by default; automatically yes with OVT_YES=1; no without a terminal.
confirm() {
    local answer
    [ "${OVT_YES:-0}" = "1" ] && return 0
    [ -t 0 ] || return 1
    printf '%s [Y/n] ' "$1"
    read -r answer || return 1
    case "$answer" in
        ""|y|Y|yes|Yes|j|J) return 0 ;;
        *) return 1 ;;
    esac
}
