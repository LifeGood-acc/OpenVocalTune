# Changelog

## Unreleased

- **Live:** vibrato and moves of about a semitone follow a newer pitch, so the correction matches the sound that is already playing. The announced delay stays 2.5 ms. Larger leaps still wait for the confirmed pitch.
- The handbook states how long a new note takes to be recognised, per voice, instead of one figure of 25 ms for every voice.

## 1.2.0 - 2026-12-24, move notes by hand

- **Notes view** in OVT: switch from **Graph** to **Notes**, click **Record notes**, play the song, and the sung notes
  appear as blocks on a time line.
- **Drag notes** to other pitches, in scale steps or in cents; move where a note begins and ends; split and join notes.
- **As sung** leaves spoken words alone; **Nearest note** and **Follow scale** set or take back a change.
- **Retune speed and Vibrato per note**, **My edits** on/off for comparing, undo and redo, and a larger view.
- Your changes are saved in the song. If the singing no longer matches the notes, your edits pause, with
  **Move notes to fit** and **Use anyway**.
- **Better sound:** cleaner jumps between notes in the Live quality mode and steadier loudness on large upward shifts.

Known limits:

- Pitch only: notes cannot be moved in time or changed in length.
- The song has to be played once with Record notes on; no sound is recorded, up to 20 minutes of singing.
- Changes are applied only while the song plays. Not in OVT MIDI.
- A moved vocal is noticed after a few seconds of singing; very short parts can go unnoticed.
- Not yet tried in Logic or Ableton Live by us.
- The downloads are not signed.

## 1.1.0 - 2026-12-23, first public beta

- **OVT**: real-time pitch correction for a single voice, with key and scale (or your own notes), Retune speed,
  Transition, Humanize, Flex, Amount and Tracking.
- **Voice shaping**: transpose, detune, Concert A, throat, formant preservation, natural and added vibrato, mix and gain.
- **Auto**: listens to the voice and sets voice type, key and correction in the style Natural, Modern or Hard.
- **OVT Key**: finds key and tuning of a beat, while it plays or from a file, and sends them to OVT.
- **OVT MIDI**: tunes to the notes you play.
- **Quality modes**: Live, Low Latency and High Quality.
- **Presets**: factory presets including a Rap group, your own presets, A/B, undo and redo.
- **Looks**: Chrome, Neon, Cobalt and Carbon; resizable window.
- **Formats**: Audio Unit and VST3 on macOS (Apple silicon and Intel), VST3 on Windows; Linux VST3 from source.

Known limits:

- Not yet tried in Logic or Ableton Live by us; tested automatically on macOS, Windows and Linux.
- OVT Key gets the key right in about two of three hip-hop songs.
- Very fast lines can smear with a long Transition.
- The Live quality mode is weaker with large pitch shifts.
- Dry, single voices only.
- The downloads are not signed.
