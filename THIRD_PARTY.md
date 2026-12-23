# Third-party components

Versions as inventoried in `JUCE.spdx.json` of JUCE 9.0.7. The full licence texts are in `packaging/NOTICES.txt`, taken from
the JUCE source tree by `packaging/make_notices.sh` (run it again after a JUCE update). This file, `LICENSE`,
`NOTICES.txt` and `OFL.txt` are put into the `Contents/Resources` folder of every plug-in that is distributed.

| Component | Licence | Used for |
|---|---|---|
| JUCE 9.0.7 | AGPL-3.0-only (used here; JUCE also offers a commercial licence) | plug-in framework and user interface |
| VST3 SDK 3.8.0 (bundled with JUCE) | MIT, Copyright (c) 2025 Steinberg Media Technologies GmbH | VST3 format |
| AudioUnitSDK 1.1.0 (bundled) | Apache-2.0 | Audio Unit format |
| zlib 1.3.2 | Zlib | compression |
| libpng 1.6.58 | libpng-2.0 | images |
| libjpeg 10 | IJG: "this software is based in part on the work of the Independent JPEG Group" | images |
| libwebp 1.6.0 | BSD-3-Clause | images |
| HarfBuzz 15.0.0 | MIT (Modern Variant) | text shaping |
| SheenBidi 2.9.0 | Apache-2.0 | bidirectional text |
| LunaSVG 3.5.0, PlutoVG 1.3.2 | MIT | vector graphics |
| FreeType rasteriser and stroker (inside PlutoVG) | FreeType Project Licence | vector graphics |
| stb_image, stb_image_write, stb_truetype (inside PlutoVG) | MIT or public domain | vector graphics |
| FLAC 1.5.0, libogg 1.3.6, libvorbis 1.3.7, Opus 1.6.1, opusfile, libopusenc | BSD-3-Clause | audio file codecs (OVT Key only) |
| Fira Sans (Regular, Medium), Copyright (c) 2012-2016, The Mozilla Foundation and Telefonica S.A. | SIL OFL 1.1 | interface font |
| Barlow Semi Condensed SemiBold, Copyright 2017 The Barlow Project Authors | SIL OFL 1.1 | display font |
| Chakra Petch SemiBold, Copyright 2018 The Chakra Petch Project Authors | SIL OFL 1.1 | display font |
| Outfit SemiBold, Copyright 2021 The Outfit Project Authors | SIL OFL 1.1 | display font |

The list was checked against the symbols of the built Linux plug-ins; AudioUnitSDK is only in the Audio Units. On Linux the
system's own FreeType and Fontconfig are used as shared libraries and are not distributed. The DSP core under `dsp/` uses only the C++ standard library.

Font files are in `plugin/ui/assets/`, reduced to the Latin character set used by the plug-in (Outfit fixed at weight
600). The full SIL Open Font License 1.1 and the copyright notices are in `plugin/ui/assets/OFL.txt`; include that file
with every binary distribution.

## Key detection: where the numbers come from

The numbers in `dsp/key/KeyModelData.h` were fitted to recordings, loops and generated pieces. No audio is contained. Used were:

- **FMAK: A Dataset of Key and Mode Annotations for the Free Music Archive**, Stella Wong, 2024, CC BY 4.0,
  https://doi.org/10.5281/zenodo.10719860. The audio comes from the FMA dataset by Michael Defferrard, Kirell Benzi, Pierre Vandergheynst
  and Xavier Bresson, https://github.com/mdeff/fma, under the licences chosen by the artists.
- **Freesound Loop Dataset**, Antonio Ramires, Frederic Font, Dmitry Bogdanov, Jordan B. L. Smith, Yi-Hsuan Yang, Joann Ching, Bo-Yu Chen,
  Yueh-Kao Wu, Hsu Wei-Han and Xavier Serra, 2020, CC BY 4.0, https://doi.org/10.5281/zenodo.3967852. The loops are under the licences chosen
  by their authors.

Only tracks and loops that are in the public domain or under CC0, CC BY or CC BY-SA were selected; three FMA tracks carry no licence in the FMA
metadata. `bench/key/TRAINING_SOURCES.csv` lists the selection with title, author and licence. Thanks to all of them.

Build and test tools that are not part of the plug-in: CMake (BSD-3-Clause), pluginval, ccache.

VST is a registered trademark of Steinberg Media Technologies GmbH; using the VST logo is subject to Steinberg's usage
guidelines. Audio Units, Logic Pro and macOS are trademarks of Apple Inc. Ableton and Live are trademarks of Ableton AG.
These names are used only to describe compatibility.
