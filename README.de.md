# OVT: Open Vocal Tune

[English](README.md) · Deutsch

<img src="docs/images/icon.png" width="96" height="96" alt="Symbol von OVT: eine rote Stimmgabel auf hellgrauer Kachel">

OVT (Open Vocal Tune) ist ein kostenloses, quelloffenes Plug-in zur Gesangsstimmung, das die Tonhöhe einer einzelnen Stimme in
Echtzeit korrigiert. Es gibt es als Audio Unit und VST3 für macOS und als VST3 für Windows, und es ist vor allem für
Rap- und Hip-Hop-Vocals (Trap, Cloud Rap) gedacht, mit eigenen Presets dafür. Ein zweites Plug-in liest die Tonart aus
deinem Beat und schickt sie hinüber.

![Titelbild: OVT mit dem Preset Hard Tune und davor OVT Key, daneben der Text "Real-time vocal tuning for macOS and Windows"](docs/images/cover.png)

[Download](#download) · [Schnellstart](#schnellstart) · [Funktionen](#was-du-damit-machen-kannst) ·
[Grenzen](#grenzen-die-du-kennen-solltest) · [Installieren](#installieren) · [Bauen](#aus-dem-quellcode-bauen) ·
[Lizenz](#lizenz)

## Download

Die neueste Version gibt es auf der [Releases-Seite](../../releases): das Installationspaket `.pkg` für macOS oder die
ZIP-Datei für Windows. Das ausführliche [Handbuch](docs/MANUAL.de.md) erklärt Installation, alle Regler und
Problemlösung.

## Schnellstart

1. **OVT Key** auf die Spur mit dem Beat setzen und abspielen, oder die Beat-Datei in sein Fenster ziehen.
2. **OVT** auf die Gesangsspur setzen und in OVT Key auf **Send to all OVT plugins** klicken.
3. Ein Preset wählen (zum Beispiel **Trap Lead** oder **Cloud Rap**), oder auf **Auto** klicken und ein paar Sekunden
   singen.

## Die drei Plug-ins

| Plug-in | Wohin | Was es tut |
| --- | --- | --- |
| **OVT** | Gesangsspur, Audio-Effekt | stimmt deine Stimme auf Tonart oder Skala; **Auto** stellt das meiste ein |
| **OVT MIDI** | Gesangsspur, mit MIDI dorthin geleitet | stimmt auf die Töne, die du spielst |
| **OVT Key** | Beat-Spur, Audio-Effekt | findet Tonart und Stimmung des Beats und sendet sie an OVT |

![OVT mit dem Preset Hard Tune: Die Grafik zeigt die gesungene und die korrigierte Linie](docs/images/main.png)

## Was du damit machen kannst

- **Von unauffällig bis Roboter stimmen** mit Retune speed, Transition, Humanize, Flex, Amount und Tracking.
- **Mit Auto anfangen.** Es hört deiner Stimme zu und stellt Stimmlage, Tonart und Korrektur ein, im Stil Natural,
  Modern oder Hard. Undo nimmt es zurück.
- **Die Tonart aus dem Beat holen** mit OVT Key, auch wenn der Beat nicht auf 440 Hz gestimmt ist.
- **Die Stimme formen:** Transpose, Detune, Throat und Formanten, vorhandenes und zugeschaltetes Vibrato.
- **Aufnehmen oder mischen:** drei Qualitätsstufen (Live, Low Latency, High Quality). Das Plug-in zeigt seine
  Verzögerung an.
- **Die Melodie selbst spielen** mit OVT MIDI.
- **Einzelne Töne von Hand verschieben:** einmal aufnehmen, dann ein schiefes Wort dorthin ziehen, wo es hingehört.
- **Vergleichen und behalten:** Werks-Presets (mit Gruppe Rap), eigene Presets, A/B, Undo und Redo.
- **Aussehen wählen:** Chrome, Neon, Cobalt oder Carbon.

Die Oberfläche der Plug-ins ist englisch.

**Töne von Hand verschieben:** auf **Notes** umschalten, **Record notes** klicken, den Song abspielen, stoppen und ziehen. Du
kannst Töne auch teilen und verbinden, gesprochene Wörter lassen wie gesungen und Retune speed und Vibrato pro Ton einstellen.
Geändert wird nur die Tonhöhe, nicht das Timing ([Handbuch](docs/MANUAL.de.md#6-töne-von-hand-verschieben)).

![Die Ansicht Notes: gesungene Töne als Blöcke auf einer Zeitleiste, einige von Hand verschoben](docs/images/notes.png)

![Auto hört der Stimme zu, mit Fortschrittsanzeige im Knopf und Cancel-Knopf](docs/images/auto-listening.png)

![Ergebnis von Auto: ein Satz dazu, was gehört wurde, Undo und die Wahl zwischen Recording und Mixing](docs/images/auto-result.png)

![OVT Key zeigt Ab-Dur aus einer hineingezogenen Beat-Datei, weitere Vorschläge, die Stimmung des Beats und den Senden-Knopf](docs/images/key.png)

![Preset-Menü mit den Gruppen Utility, Rap, Natural, Modern, Effect und eigenen Presets](docs/images/presets.png)

![OVT MIDI mit dem Schalter Tune to auf MIDI](docs/images/midi.png)

![Die vier Farbschemata Chrome, Neon, Cobalt und Carbon](docs/images/themes.png)

![Das Farbmenü hinter dem Knopf mit den vier Quadraten](docs/images/appearance.png)

## Grenzen, die du kennen solltest

- Dies ist eine erste Beta. Sie wird unter macOS, Windows und Linux automatisch getestet, aber wir haben sie **noch nicht
  in Logic oder Ableton Live ausprobiert**.
- OVT Key trifft die Tonart bei etwa zwei von drei Hip-Hop-Songs. Prüf sie mit den Ohren und probier die anderen
  Vorschläge.
- Töne von Hand: nur Tonhöhe; der Song muss einmal gelaufen sein; nicht in OVT MIDI.
- Bei sehr schnellen Zeilen können Töne verschmieren, wenn Transition lang eingestellt ist.
- Die Qualitätsstufe Live klingt bei weiten Tonhöhenverschiebungen schwächer als die anderen beiden.
- Gedacht für eine **trockene, einzelne Stimme** (oder ein einstimmiges Instrument). Akkorde oder mehrere Stimmen
  gleichzeitig kann es nicht korrigieren.
- Die Downloads sind **nicht** mit einem Entwicklerzertifikat **signiert**, deshalb blockiert macOS das Paket zunächst.

## Installieren

**macOS:** die `.pkg`-Datei öffnen. Der erste Versuch wird blockiert: auf **Fertig** klicken, dann
**Systemeinstellungen > Datenschutz & Sicherheit** öffnen, nach unten scrollen und auf **Dennoch öffnen** klicken.
Danach Logic bzw. Live neu starten.

**Windows:** Musikprogramm schließen, den Download entpacken und die drei `.vst3`-Ordner nach
`C:\Program Files\Common Files\VST3` kopieren.

Installiere nur Dateien, deren Herkunft du kennst. Einzelheiten und Entfernen:
[Handbuch, "Installieren"](docs/MANUAL.de.md#1-installieren).

## Aus dem Quellcode bauen

Du brauchst CMake ab 3.22 und einen C++20-Compiler. JUCE 9.0.7 wird beim Konfigurieren heruntergeladen.

**macOS** (baut, signiert ad hoc, installiert für deinen Benutzer und prüft mit `auval`):

```sh
bash packaging/build_mac.command
```

**Windows** (Visual Studio 2022):

```sh
cmake -S . -B build -A x64
cmake --build build --config Release
```

**Linux** (die Entwicklerpakete stehen im [CI-Ablauf](.github/workflows/build.yml)):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Die gebauten Plug-ins liegen in den Ordnern `*_artefacts` unter `build/`.

## Lizenz

OVT ist freie Software unter der [GNU Affero General Public License, ausschließlich Version 3](LICENSE). Es baut
auf [JUCE 9](https://juce.com) auf, das unter derselben Lizenz genutzt wird. Du darfst es nutzen, ändern und weitergeben;
gibst du es weiter, müssen die Empfänger den vollständigen Quellcode unter derselben Lizenz bekommen können. Aufnahmen,
die du damit machst, sind davon nicht betroffen. Fremde Bestandteile und Datenquellen: [THIRD_PARTY.md](THIRD_PARTY.md).

Änderungen: [CHANGELOG.md](CHANGELOG.md) (englisch).
