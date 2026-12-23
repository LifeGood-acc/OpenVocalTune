#!/bin/bash
# Prints NOTICES.txt: the licence texts of the third-party code inside the plug-ins, taken from the JUCE source tree.
#   bash packaging/make_notices.sh <JUCE folder> > packaging/NOTICES.txt
# Run it again after every JUCE update; the Linux CI job compares. What is listed was checked against the symbols of the
# built plug-ins, plus the Audio Unit code that only macOS builds have. The embedded fonts have their own OFL.txt.
set -euo pipefail
export LC_ALL=C

[ -d "${1:-}/modules" ] || { echo "usage: make_notices.sh <JUCE folder>" >&2; exit 1; }
M="$1/modules"
G="$M/juce_graphics"
C="$M/juce_audio_formats/codecs"
PLUTO="$G/drawables/lunasvg/plutovg"

section() {
    printf '\n\n%s\n%s\n' "================================================================================" "$1"
    if [ -n "${2:-}" ]; then printf '%s\n' "$2"; fi
    printf '%s\n\n' "================================================================================"
}

# whole <file>: the text without carriage returns; FTL.TXT is Latin-1, everything else UTF-8
whole() {
    [ -s "$1" ] || { echo "missing: $1" >&2; exit 1; }
    case "$1" in
        */FTL.TXT) iconv -f ISO-8859-1 -t UTF-8 "$1" ;;
        *)         cat "$1" ;;
    esac | tr -d '\r\f'
}

# part <file> <first line, regex> <last line, regex>
part() {
    local text
    text="$(whole "$1" | awk -v from="$2" -v to="$3" '!on && !found && $0 ~ from { on = 1 } on { print } on && $0 ~ to { found = 1; on = 0 } END { exit !found }')" \
        || { echo "passage not found: $1" >&2; exit 1; }
    printf '%s\n' "$text"
}

cat <<'TEXT'
Third-party notices for OVT, OVT MIDI and OVT Key

The plug-ins contain the software listed below. The licence texts are reproduced unchanged. The licences of the embedded
fonts are in OFL.txt, an overview is in THIRD_PARTY.md.

This software is based in part on the work of the Independent JPEG Group.
Portions of this software are copyright (c) 2006 The FreeType Project (www.freetype.org). All rights reserved.
The key detection numbers (dsp/key/KeyModelData.h) were fitted to CC0, CC BY and CC BY-SA audio from FMAK / Free Music Archive (doi 10.5281/zenodo.10719860) and the Freesound Loop Dataset (doi 10.5281/zenodo.3967852), plus generated pieces; no audio is contained.
TEXT

section "JUCE 9.0.7" "https://juce.com"
cat <<'TEXT'
Copyright (c) Raw Material Software Limited

JUCE is available under the GNU Affero General Public License version 3 (https://www.gnu.org/licenses/agpl-3.0.html) or
under the JUCE 9 End User Licence Agreement (https://juce.com/legal/juce-9-licence/).
TEXT

section "VST 3 SDK 3.8.0"
whole "$M/juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt"
section "AudioUnitSDK 1.1.0" "Audio Unit versions only (macOS)"
echo "Copyright (c) Apple Inc. All rights reserved."; echo
whole "$M/juce_audio_plugin_client/AU/AudioUnitSDK/LICENSE.txt"
section "SheenBidi 2.9.0"
echo "Copyright (C) Muhammad Tayyab Akram"; echo
whole "$G/unicode/sheenbidi/LICENSE"
section "HarfBuzz 15.0.0"
whole "$G/fonts/harfbuzz/COPYING"
section "fast-hash" "used in HarfBuzz"
part "$G/fonts/harfbuzz/hb-algs.hh" "Copyright .C. 2012 Zilong Tan" "^ *SOFTWARE\\.$"
section "zlib 1.3.2"
whole "$M/juce_core/zip/zlib/LICENSE"
section "libpng 1.6.58"
whole "$G/image_formats/pnglib/LICENSE"
section "Independent JPEG Group's software, release 10"
part "$G/image_formats/jpglib/README" "^LEGAL ISSUES\$" "assumed by the product vendor"
section "libwebp 1.6.0"
whole "$G/image_formats/libwebp/COPYING"
section "LunaSVG 3.5.0"
whole "$G/drawables/lunasvg/LICENSE"
section "PlutoVG 1.3.2"
whole "$PLUTO/LICENSE"
section "FreeType" "rasteriser and stroker, used in PlutoVG"
whole "$PLUTO/source/FTL.TXT"
section "stb_image, stb_image_write, stb_truetype" "used in PlutoVG"
part "$PLUTO/source/plutovg-stb-truetype.h" "^ALTERNATIVE A - MIT License" "^SOFTWARE\\.$"
section "FLAC 1.5.0" "OVT Key only"
whole "$C/flac/Flac Licence.txt"
section "libogg 1.3.6" "OVT Key only"
whole "$C/ogg/COPYING"
section "libvorbis 1.3.7" "OVT Key only"
whole "$C/vorbis/COPYING"
echo
part "$C/vorbis/lib/lpc.c" "^/. Copyright 1992, 1993, 1994" "^ *Carsten Bormann"
section "Opus 1.6.1" "OVT Key only"
whole "$C/opus/opus/COPYING"
section "KISS FFT" "used in Opus; OVT Key only"
part "$C/opus/opus/celt/_kiss_fft_guts.h" "Copyright" "POSSIBILITY OF SUCH DAMAGE"
section "opusfile 0.12" "OVT Key only"
whole "$C/opus/opusfile/COPYING"
section "libopusenc 0.3" "OVT Key only"
whole "$C/opus/libopusenc/COPYING"
echo
part "$C/opus/libopusenc/src/resample.c" "Copyright" "POSSIBILITY OF SUCH DAMAGE"
echo
part "$C/opus/libopusenc/src/unicode_support.c" "Copyright" "POSSIBILITY OF SUCH DAMAGE"
