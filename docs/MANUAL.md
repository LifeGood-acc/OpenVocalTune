# OVT (Open Vocal Tune) Manual

English · [Deutsch](MANUAL.de.md)

OVT corrects the pitch of a single voice (or a one-note instrument) in real time.

> What has been checked: the statements about how Logic Pro and Ableton Live behave come from documentation, source code
> and reports and have not yet been verified in the programs themselves. The steps therefore describe what to look for;
> menu names can differ with version and language.

## In 5 minutes to a finished vocal

You have a beat and want to sing or rap over it.

0. **Install** (section 1). In Logic you then find the plug-in in an **Audio FX** slot under
   **Audio Units > Open Vocal Tune**.
1. **Beat in.** Put the beat (the instrumental) on its own audio track.
2. **Find the key.** Put **OVT Key** on this track as an effect and play the beat. Or drop the audio file of the
   beat straight into the OVT Key window, which is faster.
3. **Send the key.** Put **OVT** on your vocal track, then click **Send to all OVT plugins** in OVT
   Key. OVT shows a notice with the new key.
4. **Press Auto.** Click **Auto** in OVT and sing, or play your track, until Auto is done (usually after a few
   seconds). The settings are applied by themselves. **To sing live**, Logic has to let your microphone through: switch
   on **R** (record enable) or **I** (input monitoring) on the vocal track. In Live: **Arm** the track or set
   **Monitor** to **In**.
5. **Pick a style.** **Natural** (you hardly hear it), **Modern** (tight and audibly tuned, long notes stand still,
   transitions are soft) or **Hard** (robot effect). You can switch at any time.

Done. If something is not to your liking, press **Undo** or turn **Retune speed** and **Transition**. One single word still wrong? Move it by hand (section 6).

**Recording tips**

- Record **dry**: no reverb, no echo, no other pitch correction before OVT.
- Do not turn the headphones up too far. If the beat bleeds into the microphone, OVT hears it too. Low content
  in particular (bass, 808) can make the detection land **an octave too low**.
- Use closed headphones and keep the microphone close to your mouth.
- To monitor while you sing: set **Quality** to **Low Latency**. For mixing: **High Quality**.
- While singing, listen to **the corrected voice only**: direct monitoring on the interface off, **Mix** at 100 %.

## 1. Install

### macOS: installer package (.pkg, recommended)

**Get the package:** on the project's [Releases page](../../../releases), download `OVT-<version>-macOS.pkg`
from the newest release.

**Install:** double-click the package. It is not notarised by Apple, so **macOS blocks the first try** if it was
downloaded. To allow it:

1. Double-click. In the warning click **Done**, **not** "Move to Trash".
2. Open **System Settings > Privacy & Security**, scroll to the bottom and click **Open Anyway**. The button only appears
   after you have tried the double-click.
3. Confirm once more and enter your Mac password.

Then restart Logic or Live.

Only do this with packages whose origin you know. If you downloaded single `.component` or `.vst3` folders instead, the
button is often not offered; then use Terminal:

    xattr -dr com.apple.quarantine "/path/to/OVT.component"

The package installs for all users into `/Library/Audio/Plug-Ins`. Keep only **one** copy, either the one from the
package or the one you built in your user folder, otherwise the program may load the old one.

### Windows (VST3)

Download `OVT-<version>-Windows-VST3.zip` from the [Releases page](../../../releases) and unzip it. Close your music program, copy
the three `.vst3` folders completely to `C:\Program Files\Common Files\VST3` and start the program again. In Ableton
Live, the VST3 system folder must be switched on under **Settings > Plug-Ins**. The plug-ins are not signed. On Windows
they have only been tested automatically, not in Live. To remove them, delete the three folders.

### macOS: build it yourself (only if you have no package)

Building has not been tried on beta versions of macOS or of the developer tools. If it fails at the Intel part,
`OVT_ARCHS=arm64 bash packaging/build_mac.command` builds for Apple silicon only.

1. Get the project folder onto the Mac.
2. Double-click `packaging/build_mac.command`.
3. If tools are missing, the script says what to do:
   - **Apple Command Line Tools** (free): click "Install" in the window, then start the script again. They should be
     enough; if the build still fails, install Xcode from the App Store, open it once and type
     `sudo xcode-select -s /Applications/Xcode.app` in Terminal.
   - **CMake**: the script can download it into the project folder (nothing is installed system-wide).
4. The first run needs the internet (JUCE is downloaded), and building takes a few minutes.

The script installs into `~/Library/Audio/Plug-Ins/Components` (Audio Unit) and `~/Library/Audio/Plug-Ins/VST3` and
checks the Audio Units with `auval`. Restart Logic or Live at the end.

If the project folder came from a download (ZIP), macOS may block the double-click. Then type `bash ` (with a space) in
the "Terminal" program, drag the file into the window and press Return.

**Updates:** Logic remembers plug-ins by their version number. If you install a new build over an old one, give it a
higher number: `OVT_BUILD_VERSION=1.2.1 bash packaging/build_mac.command` (each of the three parts below 256).

### Uninstall (macOS)

Double-click `packaging/uninstall_mac.command`. Your own presets and projects are kept.

## 2. Where do I find OVT?

### Logic Pro

**OVT** (the normal variant): insert it on the vocal track in an **Audio FX** slot and choose it under the Audio
Units of the manufacturer **Open Vocal Tune**. Best as the first plug-in, before compressor, reverb and echo.

**OVT MIDI** does **not** appear among the audio effects, only where you choose an **instrument**:

1. Create a new software instrument track.
2. Click the instrument slot and, in the group of **MIDI-controlled effects** (Audio Units), choose Open Vocal Tune >
   OVT MIDI.
3. In the header of the plug-in window, find the **Side Chain** menu and choose the vocal track there: that is how the
   voice gets into the plug-in.
4. Set up the vocal track so that its own signal cannot be heard (deselect its output), otherwise you hear the
   uncorrected voice as well. Check that the side chain still receives signal.
5. Record the target notes as a MIDI region on the instrument track, or play them live.
6. In this variant, **Tune to** is set to **MIDI** from the start.

**OVT Key**: among the audio effects like OVT, but on the track with the **beat**.

### Ableton Live

1. Settings > Plug-Ins: switch on "VST3 Plug-In System Folders" or "Audio Units".
2. Click **Rescan**. Newer versions of Live do not scan at every start. If that does not help: Rescan while holding
   Alt (full rescan).
3. Under "Plug-Ins", open the folder Open Vocal Tune and drag OVT onto the vocal track and OVT Key onto the
   track with the beat.

You only need one of the two formats. **For OVT MIDI use the VST3 in Live:** according to user reports, Audio Unit
effects receive no MIDI in Live.

Connecting MIDI in Live:

1. Put **OVT MIDI** (VST3) on the vocal track.
2. Create a MIDI track; under **MIDI To** choose the vocal track and, in the field below, **OVT MIDI**.
3. Arm the MIDI track (or set Monitor to "In") and play, or play back a MIDI clip.
4. **Tune to** in the plug-in must be set to **MIDI** (the default in this variant).

## 3. Quick start by hand (without Auto)

1. Put OVT on the vocal track.
2. Choose the **Voice** that fits (Soprano, Alto/Tenor, Low Male; Instrument and Bass Instrument for instruments).
3. Set **Key** and **Scale** of the song. If you do not know them, use OVT Key on the beat (section 4).
   Without a beat: sing a bit, look at the suggestion under **From voice** and take it with **Apply**.
4. Set **Retune speed** to taste: left "Robot", right "Natural". **Transition** makes the steps between notes softer.
5. To record while monitoring, set **Quality** to **Low Latency**; for mixing, **High Quality** (section 9).

As delivered, Scale is set to Chromatic: every semitone is allowed, so a wrong note can end up on its neighbour. With the
right key the result is much more reliable.

## 4. OVT Key: the key from the beat

OVT Key listens to the beat and tells you its key and tuning. It does not change the sound and adds no delay. It is
**not** the same as OVT MIDI, which is for playing single target notes.

### Two ways

- **Play it:** put OVT Key on the beat track and let the beat run. The display gets more certain over time. Let a
  whole verse and hook play.
- **Drop a file:** drag the beat file (WAV, AIFF, FLAC or MP3) onto **Drop your beat here**, or click the field. Nothing
  has to be played for this.

### What you see

| Element | What it does |
|---|---|
| large key | the result, with a line in words saying how certain it is |
| Could be | the next best keys; one click takes one of them |
| Change | set the key yourself if you know better |
| keyboard | how strongly each note occurs in the beat |
| Tuning of the beat | offset from standard tuning in cents and as Concert A in Hz |
| Hold | keep the result while the song goes on |
| Listen again | forget everything and listen anew |
| four coloured squares | choose the colours (section 7) |
| Also set Concert A | send the tuning along with the key |
| Send to all OVT plugins | send the key to all open OVT plug-ins |

**Same notes:** every major key has a minor sister with the same notes (for example Ab major and F minor). OVT Key
tells you so. For the correction it does not matter which of the two you take: the allowed notes are identical.

**Tuning:** some beats are not tuned to 440 Hz, for example with old or sped-up samples. If the offset is clear, switch
on **Also set Concert A**. Otherwise the corrected voice sounds slightly off against the beat.

![OVT Key with a detected key](images/key.png)

After sending, the lower left says what was sent and when. That only means it was sent. Whether the key arrived you see in
OVT itself, which shows a notice.

### Arriving in OVT

- **Key link** (below Key and Scale, on from the start): OVT takes a sent key at once and shows a notice with
  **Undo**. Switch Key link off on tracks that should keep their own key.
- **From beat / From voice:** two sources are shown at the bottom centre. **From beat** comes from OVT Key,
  **From voice** is estimated from your singing. Trust the beat more.
- A plug-in that you open later takes nothing by itself. Click **Use** under **From beat** there (valid for the last key
  sent in the past 12 hours).
- Opening a project changes nothing automatically.
- If nothing arrives, set Key and Scale by hand. Whether sending gets through in every music program has not yet been
  checked in Logic and Live.

### How accurate is it?

Honestly: on modern beats OVT Key gets the right notes in about three of four songs. In nine of ten, the right key
is among the first three suggestions. For hip-hop it is more like two of three songs. So compare by ear and try the
alternatives under **Could be**, especially with beats that have little melody. If the beat is detuned, send
**Concert A** along (**Also set Concert A**). There is one key per song, and only the newest 6 minutes count.

## 5. Auto

**Auto** listens to your voice for a moment and sets most things itself.

1. If you have a beat: first send the key with OVT Key.
2. Click **Auto** at the top left, above the retune knob.
3. Sing, or play the vocal track (without the beat on this track). To sing live, switch on record enable (**R**) or input
   monitoring (**I**) on the track, in Live **Arm** or **Monitor** "In". Auto needs about 5 to 7 seconds of audible voice
   and in our tests was done after about 12 seconds at the latest. Different notes and a few long ones help.
4. Done. Auto applies the settings **by itself**, there is nothing to confirm.

While Auto listens, the button shows the progress ("Listening, 58%"). A click on it or on **Cancel** stops it, and
nothing is changed. No sound arriving? Is playback running? Is the voice really on this track?

![Auto listening](images/auto-listening.png)

Afterwards a sentence above the graph says what Auto heard, for example "Low male voice, F minor from your beat, light
vibrato kept". The button is then called **Auto: listen again**, for instance for a different voice.

![Result of Auto](images/auto-result.png)

**The three styles** are below the Auto button. You can switch them later without singing again:

| Style | Sound |
|---|---|
| Natural | unobtrusive, the voice stays lively |
| Modern | tight and audibly tuned, long notes stand still, transitions are soft |
| Hard | every note snaps into place (robot effect) |

If you have turned knobs since, a click on the style brings the Auto settings back. A key or voice type that you
corrected yourself is kept when you switch styles.

**Auto sets:** Voice, Tracking, Key and Scale, Retune speed, Transition, Humanize, Flex, Amount and Natural (vibrato). If
you sang too little to recognise the voice type, your **Voice** stays.

**Auto leaves alone:** Transpose, Detune, Throat, formants, the added vibrato, Mix, Gain and Quality. In the result box
you choose the quality yourself: **Recording** (short delay) or **Mixing** (best quality). If OVT says "Delay
changed", stop playback and start it again.

**Where does the key come from?**

1. From the beat: if **Key link** is on and OVT Key has sent within the last 2 hours (or you have already used this
   very key in this plug-in).
2. Otherwise from your voice, but only if the result is clear enough (confidence of 0.5 or more on a scale of 0 to 1).
3. Otherwise your key stays. Then OVT Key on the beat helps.

**Going back:** **Undo** in the result box takes back the **last** Auto step. If you have switched the style since, press
it several times. After a click on **Recording** or **Mixing** it takes that back first, then Auto. The box disappears
after about a minute. If you have changed something else in the meantime, the button is greyed out; then go back step by
step with the undo arrow in the top bar.

## 6. Move notes by hand

One word sits wrong, one note should go somewhere else, or a spoken part gets tuned although it should not? In the
**Notes** view you record what was sung once, see it as blocks on a time line and drag single blocks up or down. Notes
you do not touch sound exactly as before. No sound is recorded and no timing is changed, only the pitch.

![The Notes view: blocks on a time line, some moved by hand, with the controls for the selected note on the right](images/notes.png)

### Quick start

1. In **OVT**, click **Notes** (the **Graph | Notes** switch at the top left of the display).
2. Click **Record notes**.
3. Play the song in your music program, with your vocal track playing through OVT. The notes appear as blocks.
4. Stop. Drag a block up or down.
5. Play again and listen.

**Record notes** records no sound, only the notes. It covers **one pass** and then switches itself off: when the song
stops (once something was sung), when a loop comes round, and as soon as you change a note, undo or press **Clear**. A
pass in which nobody sings changes nothing. Pauses between the lines do not end it.

**Tip:** record your voice in your music program first. Then play it back with **Record notes** on. Do not record the
notes while the voice itself is being recorded.

### What the blocks mean

| Block | Meaning |
|---|---|
| calm, plain | the plug-in chooses the note from **Key** and **Scale** |
| accent colour (red in Chrome) with a mark in the corner | set by hand |
| hollow with a broken line, "as sung" | left as you sang it |
| light ring around it | selected |
| grey outline | set by hand, but **My edits** is off or the edits are paused |

The note name is written in or next to the block, with cents if it sits between two notes ("Bb +20"). The thin grey line
is what you sang. On changed and selected notes, a second line shows roughly how it will come out. The strip at the
bottom shows the whole recording; changed notes stand out there.

### All operations

| You want to | Mouse | Keys |
|---|---|---|
| select a note | click it | Left / Right (previous / next), Home / End |
| select several | Shift- or Cmd/Ctrl-click; drag a frame on empty space | Shift + Left / Right; Cmd/Ctrl + A for all |
| move to another note of the scale | drag the block up or down | Up / Down |
| move by cents | hold Shift while dragging | Shift + Up / Down (10 cents) |
| move where a note begins or ends | drag its left or right edge | |
| cut a note in two | **Split**, then click the cut point; or right-click, **Split here** | after **Split**: Return cuts the selected note |
| join neighbouring notes | select them, **Join** (one note: with the next one) | |
| put exactly on the nearest note | **Nearest note** | |
| leave as sung | **As sung** | |
| follow the scale again (take back your changes) | double-click, or **Follow scale** | Delete or Backspace |
| cancel a drag, split or selection | | Esc |
| undo / redo | arrows in the top bar | Cmd/Ctrl + Z; Cmd/Ctrl + Shift + Z or Cmd/Ctrl + Y |
| scroll in time | mouse wheel, trackpad, or the strip at the bottom | |
| scroll up and down | drag on the note names; wheel over them or with Alt | |
| zoom in time | **-** / **+**, Cmd/Ctrl + wheel, or pinch | |
| see the whole recording | **Zoom to fit** (icon) | |
| follow the song | **Follow the song** (icon); scrolling while the song plays turns it off | |

A right-click on a note opens a menu with most of these. **Clear** deletes the recording and all notes (it asks first,
and undo brings them back). The space bar and other keys still go to your music program.

### Retune and Vibrato for single notes

With one or more notes selected, the panel on the right shows two sliders:

- **Retune speed** (0 to 400 ms): how fast these notes are tuned. Left is robot, right natural.
- **Vibrato** (-100 to +100 %): calms (left) or exaggerates (right) the vibrato in these notes, on top of the
  **Natural** knob.

Both start "as main knob". Double-click or the small **x** takes a slider back. Neither is available for
"as sung" notes.

### My edits, larger view

- **My edits** off: every note follows the scale again, without your changes. They are kept. Good for comparing.
- The arrows icon at the right end of the tool row (**Larger notes**) gives the notes more room; the keyboard and most
  knobs are hidden until you click it again (**Smaller notes**).

### Record again

Click **Record notes** and play the part again. Notes you edited, split or joined stay as they are where the singing is
the same (or where nobody sings this time). Where the singing is different, they are cut anew. Notes you never touched
are simply made anew.

### "The singing no longer matches these notes"

OVT compares what it hears with the recording. If they no longer fit, for example because you moved the audio region,
changed the tempo, used a new take or loaded a preset of your music program that came from another song, your edits are
**paused**: the blocks you changed turn into grey outlines and the message "The singing no longer matches these notes,
so your edits are paused." appears. Then:

- **Move notes to fit** shifts all notes to where the same words are now. The button appears when OVT finds a clear
  shift. You can undo it.
- **Use anyway** applies your edits although the singing is different.
- Or record the notes again with **Record notes**.

It takes a few seconds of singing until OVT notices, and very short parts can go unnoticed. So:

- If you moved the vocal, use **Move notes to fit** before you record again. Otherwise your edits go to the words that are
  there now.
- Before you export, play the edited part for a few seconds and check that no message shows. An export keeps edits paused if
  they are paused at that moment.
- If you copied a part, for example the hook, and play only the copy, OVT can take it for a moved vocal. Record the notes of
  the copy as well instead of moving them.

### Where your changes are stored

The recording and the notes are saved **in your song**. They are the same for **A** and **B**, and OVT's own presets
leave them alone. Save the project as usual. Presets of your **music program** (plug-in presets, channel strips, racks)
contain the whole plug-in, notes included. If loading one replaces your edited notes, **Undo** in OVT brings them back.

### Tips for rap

- Zoom in before you edit fast lines.
- A long word or a slide often is one block: **Split** it and move only the part that sits wrong.
- Select spoken words and click **As sung**.
- Move only what bothers you. Very big jumps sound less natural.

### Limits

- Pitch only: you cannot move notes in time or change their length.
- The song must have played once with **Record notes** on, and your music program has to tell the plug-in where the song is.
- If the singing moves or changes afterwards, your edits pause (see above).
- Your changes are applied only while the song plays, not while it is stopped or bypassed.
- Not available in **OVT MIDI**.
- Up to 20 minutes of singing can be recorded; long silence does not count.

## 7. All controls

**Using the knobs:** drag (up/right = more), hold Shift for fine steps, mouse wheel, double-click = default, right-click
for "Reset to default", "Type a value" and your music program's menu (for example automation).

### Top bar

| Element | What it does |
|---|---|
| the word "OVT" | choose the window size (70 to 200 %); you can also drag the lower right corner |
| preset selector and arrows | factory and own presets; "(edited)" = changed since loading |
| Save | save your own preset; the preset menu also deletes presets and opens the preset folder |
| four coloured squares (Appearance) | choose the colours |
| Undo / Redo (arrows) | step back and forward: your changes, presets, A/B, Auto, sent key. Automation does not count |
| A / B, Copy to B/A | compare two settings |
| Bypass | the original voice, without a jump in timing |

### Colours (Appearance)

The button with the four squares opens the choice. It applies to all OVT windows, OVT Key included, and is
remembered. It does not change the sound.

| Theme | Look |
|---|---|
| **Chrome** (default) | silver front, black displays, red accents |
| Neon | dark blue-black with pink and cyan |
| Cobalt | strong blue, white caps, coral red |
| Carbon | neutral dark grey as in the dark mode of many programs, ice blue |

![Colour menu](images/appearance.png)

Your own presets are on the Mac in `~/Library/Audio/Presets/Open Vocal Tune/OVT`, on Windows in
`%APPDATA%\Open Vocal Tune\OVT\Presets`, and are shared by OVT and OVT MIDI.

### Display

| Element | What it does |
|---|---|
| Graph / Notes | switch between the pitch graph and editing notes by hand (section 6; not in OVT MIDI) |
| Auto, with Natural / Modern / Hard below | set up automatically and choose the style (section 5) |
| Retune speed (0 to 400 ms) | how firmly the held note is kept on pitch. 0 = at once (robot effect, but only if **Transition** is 0 as well), 20 to 50 ms sounds tight, higher stays more natural |
| pitch graph | wide line: sung (wider = louder); thin line: corrected; blocks: target notes |
| note display | target note and offset in cents ("In tune", "sharp" = too high, "flat" = too low). C3 is middle C |

### Key and input

| Element | What it does |
|---|---|
| Key | root note of the song |
| Scale | Major, Natural Minor, Harmonic Minor, Melodic Minor, Chromatic, Major/Minor Pentatonic, Blues, Dorian, Phrygian, Lydian, Mixolydian, Locrian, Whole Tone, Custom |
| keyboard | shows the allowed notes; a click switches a note on or off (changes to Custom) |
| From voice, Apply, round arrow | key suggestion from your singing, take it, listen anew (major and natural minor only) |
| From beat | key from OVT Key; **Use** takes it, "In use" means it is already set |
| Key link | take a sent key at once (section 4) |
| Voice | voice type; prevents octave errors in the detection |
| Quality | Low Latency (recording), High Quality (mixing) or Live (shortest delay); the delay in ms is shown next to it (section 9) |
| Tune to (MIDI variant only) | Scale = the scale; MIDI = only the held MIDI notes, in exactly their octave. MIDI is the default |

### Correction

| Knob | What it does |
|---|---|
| Transition (0 to 400 ms) | how softly the pitch glides to the next note. At 0, or below Retune speed, it moves as fast as Retune speed. In automation the knob is called "Note Transition" |
| Humanize | loosens the correction on long notes, short ones stay tight |
| Flex | corrects only close to a note; slides and bends are kept |
| Amount | how much of the error is removed: 100 % all of it, 0 % none |
| Tracking | how readily the pitch is followed: higher for a breathy voice, lower if noises get corrected too |

### Pitch

| Knob | What it does |
|---|---|
| Transpose (-24 to +24) | move the whole voice in semitones |
| Detune (-100 to +100 cents) | fine tuning of the whole voice |
| Concert A (415 to 466 Hz) | reference pitch of the recording; change only if the instruments are not at 440 Hz |
| Throat (-12 to +12) | the voice sounds bigger (left) or smaller (right) without changing the pitch |
| Preserve formants | on: the character of the voice stays when shifting. Off: it moves along, like a faster or slower tape |

### Vibrato

| Element | What it does |
|---|---|
| vibrato shape | off, Sine (as sung), Ramp (sawtooth, effect), Square (jumps like a trill) |
| Natural (-100 to +100 %) | damp (left) or strengthen (right) the vibrato already in the voice |
| Rate, Depth, Onset | speed, strength (cents) and onset delay of the added vibrato; only with a shape selected |

### Output

| Knob | What it does |
|---|---|
| Mix | share of original and corrected voice, both in time |
| Gain (-24 to +12 dB) | output level |

### Factory presets

The preset menu lists them in groups, among them **Rap**:

| Rap preset | What it is for |
|---|---|
| Trap Lead | hard, clearly audible trap lead |
| Melodic Hook | sung hook: tuned hard, long notes get a light vibrato |
| Cloud Rap | dreamy: long glides from note to note, a slightly brighter, smaller voice |
| Dark Drill | dark, low voice (sets **Voice** to Low Male) |
| Rap Verse | verses between speaking and singing: spoken parts are left more alone |
| Ad-Libs | interjections on their own track: tuned at once, without vibrato, smaller voice |
| Low Double | a double one octave lower and quieter, on a copy of the lead |

The others: Init, Natural Lead, Transparent Touch, Modern Pop, Hard Tune, Robot Classic, Soft Backing, Low Male Natural,
Soprano Natural, Low Latency Start, Octave Down Double, Deep Voice, Vibrato Tamer, Added Vibrato, Bass Instrument.

No factory preset, Init included, changes key, scale, your own notes, Concert A or the MIDI switch.

**Low Latency Start** replaces the sound settings. If you only want a shorter delay after Auto, set **Quality** to
**Low Latency** or click **Recording** in the result box of Auto.

## 8. Recipes

Starting points, not laws. Always set Voice, Key and Scale first.

### Rap, trap, cloud rap

**Three things first:**

- Record dry and close to the microphone, the beat on headphones only.
- In this style the **right key** matters more than any other setting.
- On trap beats, check the suggestion of OVT Key by ear and try **Could be** too.

**Trap:**

1. Get the key from the beat with **OVT Key** and send it.
2. On the lead, preset *Trap Lead* (Retune 1 ms, Transition 40 ms, Natural -40 %, Throat -0.5).
3. Put ad-libs on **their own track** with the preset *Ad-Libs*.
4. For more weight: copy the lead to a second track, use the preset *Low Double* there (one octave down) and mix it
   quietly underneath.

**Cloud rap:**

1. Preset *Cloud Rap* (Retune 3 ms, Transition 160 ms, Natural -50 %, Throat +0.7).
2. In Logic or Live, add a long reverb and an echo in the tempo of the song **after** OVT.
3. Record doubles and pan one left and one right.

Reverb, echo and doubles are part of this sound but do not come from pitch correction. OVT itself has no reverb and
no echo.

**Half-spoken verse:** preset *Rap Verse* (Retune 10 ms, Transition 60 ms, Flex 35 %, Amount 95 %, Tracking 60 %).
**Flex** corrects only what is already close to a note, so spoken words and slides between notes stay more as you made
them. **Auto** in the style **Natural** also leaves spoken parts largely alone and mainly catches held notes.

**Mumbled, low or creaky:** set **Voice** to **Low Male**. If the voice is not picked up reliably, turn **Tracking** up.
If noises get corrected too, turn it down.

**Freestyle without a clear key:** without a sent key from the beat, **Auto** keeps your key if it cannot hear one
clearly enough in your voice. Then set Key and Scale by hand or get them from the beat with OVT Key.

**Very fast lines** (6 to 8 notes a second): the glides get shorter by themselves. If notes still smear, turn
**Transition** down (*Cloud Rap* has it high).

### Other styles and recording

**Natural** (nobody should hear it): preset *Natural Lead* (Retune 45 ms, Humanize 40 %, Flex 15 %). Even more subtle:
*Transparent Touch* (90 ms, Humanize 50 %, Flex 40 %, Amount 80 %).

**Modern pop** (tight and audibly tuned, long notes stand still, transitions are soft): style **Modern** in Auto, or the
preset *Modern Pop* (Retune 3 ms, Transition 80 ms). This also smooths real vibrato: if it should stay, turn Humanize up
or take *Natural Lead*. Retune speed decides how firmly the held note sits. If the changes between notes are too hard,
turn **Transition** above Retune speed until the steps are soft enough. If a long note wobbles, lower Retune speed a
little. If it sounds stiff, raise Humanize.

**Hard tune:** *Hard Tune* (Retune 0 ms). Humanize, Flex and Transition at 0, choose the right scale; a pentatonic makes
the jumps more obvious. *Robot Classic* also removes the vibrato and lets the formants move along.

**Recording with monitoring:**

1. Set **Quality** to **Low Latency**. After Auto, **Recording** in the result box does the same. The preset *Low Latency
   Start* is only for starting out without sound settings of your own, because it replaces them. Use **Live** only if the
   delay bothers you.
2. Set a small buffer size in your music program (64 or 128 samples; one step higher if it crackles).
3. Use wired headphones, not Bluetooth.
4. Switch off other plug-ins with latency on the track and the buses.
5. Listen to the corrected voice only: direct monitoring on the interface off, **Mix** at 100 %. Dry and corrected voice
   together sound hollow (comb filtering) in every quality mode.
6. See below about Logic's Low Latency mode.

## 9. Latency

The delay depends on Voice and Quality. The exact value is shown in the plug-in at **Quality**. Roughly, at 48 kHz
(OVT Key adds none):

| Voice | Live | Low Latency | High Quality |
|---|---|---|---|
| Soprano | 2.5 ms | 8 ms | 19 ms |
| Alto/Tenor | 2.5 ms | 8 ms | 24 ms |
| Low Male | 2.5 ms | 9 ms | 32 ms |
| Instrument | 2.5 ms | 8 ms | 28 ms |
| Bass Instrument | 2.5 ms | 20 ms | 46 ms |

**Which mode?**

- **Low Latency** is the recommendation for recording.
- **High Quality** is for mixing.
- Use **Live** only if the delay bothers you while singing. It sounds somewhat rougher, especially with low voices and
  large pitch jumps.

**Important:** the numbers say when the **sound** arrives. Recognising a new note takes longer, and it depends on the voice. Until the pitch stays within 50 cents: about 6–10 ms for soprano, 10–17 ms for alto/tenor, 15–27 ms for a low male voice, 11–21 ms for an instrument, and 20–46 ms for a bass instrument. **Retune speed** is on top of that. At 0 ms, recognition is the whole wait. At 20 ms, 63 % of whatever error is left is gone after those 20 ms.

In **Live**, vibrato and moves of about a semitone follow a newer view of the pitch, so the correction lines up with the sound that is already playing. The announced delay stays 2.5 ms. Larger leaps still wait for the confirmed pitch. A shorter window sits on a pitch between the two notes for a few milliseconds, and following that would smear the jump.

On top come the buffers and converters of your audio interface. During playback your music program compensates the delay.

- **After changing Voice or Quality, stop playback and start it again** so that the compensation is right. This also
  applies to presets and A/B that change these values.
- **Logic, Low Latency mode:** Logic then **silently** bypasses plug-ins whose latency is above the set limit. You hear
  no correction. Remedy: switch the mode off, raise the limit in the audio settings, or choose Low Latency or Live in
  OVT.
- **Live:** the option "Reduced Latency When Monitoring" can make monitored tracks appear shifted against the rest.

## 10. Troubleshooting

**Auto stays at "waiting for your voice".**
Start playback or sing into the microphone, and check that the voice arrives on this track. If you sing live, the vocal
track needs record enable (**R**) or input monitoring (**I**) in Logic, **Arm** or **Monitor** "In" in Live. Otherwise
nothing reaches the plug-in.

**OVT Key shows "No key yet" or is wrong.**
Let it run longer or drop the file into the window. Drums alone are not enough. Try the suggestions under "Could be" or
set the key with "Change".

**The sent key does not arrive.**
Is "Key link" on? Otherwise click "Use" under "From beat", or set Key and Scale by hand.

**The voice jumps down an octave.**
Usually bleed from the headphones or noise. Turn the headphones down, record again dry, choose the fitting Voice.

**OVT does not show up in Logic.**
Quit and restart Logic. Otherwise open Logic's **Plug-in Manager**, select OVT and have it checked again (reset and
rescan). If that does not help, restart the Mac. Look for OVT MIDI among the instruments, not the effects.

**OVT does not show up in Live.**
Switch on the plug-in folders in the settings, Rescan, if necessary Rescan while holding Alt. On Windows, check that the
three folders are in `C:\Program Files\Common Files\VST3`.

**Nothing changes after an update.**
Use a higher version number (see Install) and remove duplicate copies in `/Library` and `~/Library`.

**macOS blocks the file.**
See Install: "Open Anyway" or `xattr`.

**No audible correction.**
Bypass off? Mix and Amount at 100 %? Is **Scale** still on **Chromatic**? Is the scale right? Retune speed not too slow?
Logic Low Latency mode off? In the MIDI variant set to "MIDI": without a held note there is no target.

**No notes appear in the Notes view.**
Is **Record notes** lit and is the song actually playing? Is your vocal track (the one with OVT) playing something in that
part? "No notes found": record a part where somebody sings, with the right **Voice**. "Notes need the position in the
song": your music program does not tell plug-ins where the song is, so notes cannot be used there.

**I cannot hear my edits.**
Play the song (edits do not work while stopped). **My edits** on, **Bypass** off, **Mix** at 100 %. Does it say that the
singing no longer matches? Then use **Move notes to fit** or **Use anyway**, or record the notes again (section 6). In
Logic, check the Low Latency mode (section 9). If the timing seems off, stop and start playback.

**OVT MIDI does not react to notes.**
Check that "Tune to" is set to MIDI, and check the routing in section 2.

**Notes jump to the wrong octave or to wrong notes.**
Choose the fitting Voice, check Key and Scale, lower Tracking. Avoid bleed (playback in the microphone) and reverb before
the plug-in. OVT cannot correct chords or several voices at once.

**Your own voice sounds hollow or tinny while monitoring.**
You hear dry and corrected voice at once. Direct monitoring off, Mix at 100 %.

**Timing seems shifted.**
Stop playback and start it again.

**Build errors (macOS).**
The log is in `build-mac/build.log`, the validation logs in `build-mac/auval-*.log`.

## 11. For developers: passing it on and CI

- Installer package: `bash packaging/make_pkg.sh` (after building). It requires at least the macOS version the build was
  made for. With an Apple Developer account, sign and notarise through `OVT_APP_SIGN_ID`, `OVT_INSTALLER_SIGN_ID` and
  `OVT_NOTARY_PROFILE` (set `OVT_APP_SIGN_ID` for the build as well).
- Windows and Linux are built with CMake, see the README.
- GitHub Actions: a push to `main` builds Linux, with `[mac]` in the commit message macOS instead; documentation-only
  changes build nothing. A manual run (Actions > build > Run workflow) builds all systems or a chosen one. The results are
  artifacts of the run. Without a tag, the macOS version number is made from `CMakeLists.txt` and the run number.
- Release: push a tag `v<version>` that matches the version in `CMakeLists.txt`. CI builds all three systems and publishes
  a GitHub pre-release with the macOS package, the Windows ZIP and checksums; the text comes from `CHANGELOG.md`.
- Whoever passes OVT on must also make the source code available (README, "Licence").
