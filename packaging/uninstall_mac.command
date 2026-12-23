#!/bin/bash
# Removes OVT from this Mac (user folder, and the system folder used by the .pkg).
# Double-click in Finder or run:  bash packaging/uninstall_mac.command [--dry-run]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=packaging/lib.sh
. "$SCRIPT_DIR/lib.sh"
trap 'pause_if_interactive' EXIT

for arg in "$@"; do
    case "$arg" in
        --dry-run) DRY_RUN=1 ;;
        *) die "Unknown option: $arg" ;;
    esac
done
require_macos

user_items=()
system_items=()
for name in "${PRODUCTS[@]}"; do
    for rel in "Components/$name.component" "VST3/$name.vst3"; do
        if [ -e "$HOME/Library/Audio/Plug-Ins/$rel" ]; then
            user_items[${#user_items[@]}]="$HOME/Library/Audio/Plug-Ins/$rel"
        fi
        if [ -e "/Library/Audio/Plug-Ins/$rel" ]; then
            system_items[${#system_items[@]}]="/Library/Audio/Plug-Ins/$rel"
        fi
    done
done

if [ $(( ${#user_items[@]} + ${#system_items[@]} )) -eq 0 ]; then
    say "OVT is not installed. Nothing to do."
    exit 0
fi

say "This will be removed:"
for item in ${user_items[@]+"${user_items[@]}"} ${system_items[@]+"${system_items[@]}"}; do
    say "  $item"
done
say "Your own presets and projects are kept."
confirm "Really remove?" || { say "Cancelled, nothing changed."; exit 0; }

for item in ${user_items[@]+"${user_items[@]}"}; do
    run rm -rf "$item"
done
if [ "${#system_items[@]}" -gt 0 ]; then
    say "For the system-wide files macOS asks for your password (it stays invisible while you type)."
    for item in "${system_items[@]}"; do
        run sudo rm -rf "$item"
    done
    run sudo pkgutil --forget io.github.lifegood-acc.ovt.pkg.au >/dev/null 2>&1 || true
    run sudo pkgutil --forget io.github.lifegood-acc.ovt.pkg.vst3 >/dev/null 2>&1 || true
fi
run killall -9 AudioComponentRegistrar 2>/dev/null || true
run rm -rf "$HOME/Library/Caches/AudioUnitCache" "$HOME/Library/Caches/com.apple.audiounits.cache"
say "OVT has been removed. Restart Logic Pro or Ableton Live."
