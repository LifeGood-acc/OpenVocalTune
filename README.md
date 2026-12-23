# OVT: Open Vocal Tune

English · [Deutsch](README.de.md)

<img src="docs/images/icon.png" width="96" height="96" alt="OVT icon: a red tuning fork on a light grey tile">

OVT (Open Vocal Tune) is a free, open-source vocal tuning plug-in that corrects the pitch of a single voice in real time.
It comes as Audio Unit and VST3 for macOS and as VST3 for Windows, and it is made mainly for rap and hip-hop vocals
(trap, cloud rap), with presets for them. A second plug-in reads the key from your beat and sends it over.

![Cover: OVT with the Hard Tune preset and OVT Key in front of it, beside the words "Real-time vocal tuning for macOS and Windows"](docs/images/cover.png)

[Download](#download) · [Quick start](#quick-start) · [Features](#what-you-can-do) · [Limits](#limits-you-should-know) ·
[Install](#install) · [Build](#build-from-source) · [Licence](#licence)

## Download

Get the latest version from the [Releases page](../../releases): the `.pkg` installer for macOS or the ZIP file for
Windows. The full [manual](docs/MANUAL.md) covers installing, every control and troubleshooting.

## Quick start

1. Put **OVT Key** on the track with the beat and play it, or drop the beat file into its window.
2. Put **OVT** on your vocal track and click **Send to all OVT plugins** in OVT Key.
3. Pick a preset (for example **Trap Lead** or **Cloud Rap**), or click **Auto** and sing for a few seconds.

## The three plug-ins

| Plug-in | Where it goes | What it does |
| --- | --- | --- |
| **OVT** | vocal track, audio effect | tunes your voice to a key or scale; **Auto** sets most things for you |
| **OVT MIDI** | vocal track, with MIDI routed to it | tunes to the notes you play |
| **OVT Key** | beat track, audio effect | finds key and tuning of the beat and sends them to OVT |

![OVT in use with the Hard Tune preset: the pitch graph shows the sung line and the corrected line](docs/images/main.png)

## What you can do

- **Tune from subtle to robotic** with Retune speed, Transition, Humanize, Flex, Amount and Tracking.
- **Start with Auto.** It listens to your voice and sets voice type, key and correction, in the style Natural, Modern or
  Hard. Undo takes it back.
- **Take the key from the beat** with OVT Key, including a beat that is not tuned to 440 Hz.
- **Shape the voice:** transpose, detune, throat and formants, natural and added vibrato.
- **Record or mix:** three quality modes (Live, Low Latency, High Quality). The plug-in shows its delay.
- **Play the melody yourself** with OVT MIDI.
- **Move single notes by hand:** record once, then drag a wrong word or note where it belongs.
- **Compare and keep:** factory presets (with a Rap group), your own presets, A/B, undo and redo.
- **Choose a look:** Chrome, Neon, Cobalt or Carbon.

The plug-in interface is in English.

**Move notes by hand:** switch to **Notes**, click **Record notes**, play the song, stop and drag. You can also split and join
notes, leave spoken words as sung and set Retune speed and Vibrato per note. It changes pitch only, not timing
([manual](docs/MANUAL.md#6-move-notes-by-hand)).

![The Notes view: sung notes as blocks on a time line, some of them moved by hand](docs/images/notes.png)

![Auto listening to the voice, with a progress display on the button and a Cancel button](docs/images/auto-listening.png)

![Result of Auto: a sentence saying what it heard, an Undo button and the choice between Recording and Mixing](docs/images/auto-result.png)

![OVT Key showing Ab major from a dropped beat file, other candidates, the tuning of the beat and the send button](docs/images/key.png)

![Preset menu with the groups Utility, Rap, Natural, Modern, Effect and your own presets](docs/images/presets.png)

![OVT MIDI with the Tune to switch set to MIDI](docs/images/midi.png)

![The four colour themes Chrome, Neon, Cobalt and Carbon](docs/images/themes.png)

![The colour menu opened from the button with four squares](docs/images/appearance.png)

## Limits you should know

- This is a first beta. It is tested automatically on macOS, Windows and Linux, but we have **not yet tried it in Logic
  or Ableton Live**.
- OVT Key gets the key right in about two of three hip-hop songs. Check it by ear and try the other suggestions.
- Notes by hand: pitch only; the song has to be played once; not in OVT MIDI.
- In very fast lines, notes can smear when Transition is set long.
- The Live quality mode sounds weaker than the other two when the pitch is shifted a long way.
- It is for a **dry, single voice** (or a one-note instrument). It cannot correct chords or several voices at once.
- The downloads are **not signed** with a developer certificate, so macOS blocks the installer at first.

## Install

**macOS:** open the `.pkg` file. The first try is blocked: click **Done**, then open **System Settings > Privacy &
Security**, scroll down and click **Open Anyway**. Restart Logic or Live afterwards.

**Windows:** close your music program, unzip the download and copy the three `.vst3` folders to
`C:\Program Files\Common Files\VST3`.

Only install files whose origin you know. Details and removal: [manual, "Install"](docs/MANUAL.md#1-install).

## Build from source

You need CMake 3.22 or newer and a C++20 compiler. JUCE 9.0.7 is downloaded during configuration.

**macOS** (builds, signs ad hoc, installs for your user and runs `auval`):

```sh
bash packaging/build_mac.command
```

**Windows** (Visual Studio 2022):

```sh
cmake -S . -B build -A x64
cmake --build build --config Release
```

**Linux** (the development packages are listed in [the CI workflow](.github/workflows/build.yml)):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

The built plug-ins are in the `*_artefacts` folders under `build/`.

## Licence

OVT is free software under the [GNU Affero General Public License, version 3 only](LICENSE). It is built with
[JUCE 9](https://juce.com), used under the same licence. You may use it, change it and pass it on; if you pass it on, the
recipients must be able to get the complete source code under the same licence. Recordings you make with it are not
affected. Third-party components and data sources: [THIRD_PARTY.md](THIRD_PARTY.md).

Changes: [CHANGELOG.md](CHANGELOG.md).
