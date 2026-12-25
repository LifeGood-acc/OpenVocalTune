# OVT Handbuch

[English](MANUAL.md) · Deutsch

OVT korrigiert die Tonhöhe einer einzelnen Stimme (oder eines einstimmigen Instruments) in Echtzeit. Die
Bedienoberfläche ist englisch, dieses Handbuch erklärt sie auf Deutsch.

> Hinweis zum Stand: Die Angaben zum Verhalten von Logic Pro und Ableton Live stammen aus Dokumentation, Quellcode und
> Berichten und wurden noch nicht in den Programmen selbst nachgeprüft, auch nicht unter Logic Pro 13 oder macOS 27.
> Die Schritte beschreiben deshalb, wonach du suchen musst; die Menünamen können je nach Version und Sprache abweichen.

## In 5 Minuten zum fertigen Vocal

Du hast einen Beat und willst darauf singen oder rappen.

**Die Tonnamen im Plug-in sind englisch:** **B** ist das deutsche H, **Bb** ist das deutsche B. **Major** heißt Dur,
**Minor** (bzw. **Natural Minor**) heißt Moll. Beispiel: H-Moll stellst du als Key **B**, Scale **Natural Minor** ein.

So geht es:

0. **Installieren** (Abschnitt 1). In Logic findest du das Plug-in dann im Platz **Audio-Effekt** unter
   **Audio Units > Open Vocal Tune**.
1. **Beat rein.** Leg den Beat (das Instrumental) auf eine eigene Audiospur.
2. **Tonart finden.** Setz **OVT Key** als Effekt auf diese Spur und spiel den Beat ab. Oder zieh die Audiodatei
   des Beats direkt in das Fenster von OVT Key. Das geht schneller.
3. **Tonart senden.** Setz **OVT** auf deine Gesangsspur. Dann klickst du in OVT Key auf
   **Send to all OVT plugins**. In OVT erscheint ein Hinweis mit der neuen Tonart.
4. **Auto drücken.** Klick in OVT auf **Auto** und sing oder spiel deine Spur ab, bis Auto fertig ist (meist nach wenigen Sekunden).
   Die Einstellungen werden von selbst gesetzt. **Willst du live singen**, muss Logic dein Mikrofon durchlassen: auf der
   Gesangsspur **R** (scharfschalten) oder **I** (Input-Monitoring) einschalten. In Live: die Spur scharfschalten
   (**Arm**) oder **Monitor** auf **In** stellen.
5. **Stil wählen.** **Natural** (man hört es kaum), **Modern** (straff und hörbar gestimmt, lange Töne stehen
   ruhig, Übergänge sind weich) oder **Hard** (Roboter-Effekt).
   Du kannst jederzeit umschalten.

Fertig. Gefällt dir etwas nicht, drück **Undo** oder dreh an **Retune speed** und **Transition**. Sitzt nur ein Wort schief? Verschiebe es von Hand (Abschnitt 6).

**Tipps für die Aufnahme**

- Nimm **trocken** auf: kein Hall, kein Echo, keine andere Tonkorrektur vor OVT.
- Stell den Kopfhörer nicht zu laut. Wenn der Beat ins Mikrofon übersprechen kann, hört OVT mit. Vor allem
  tiefe Anteile (Bass, 808) können dazu führen, dass die Erkennung eine **Oktave zu tief** liegt.
- Nimm geschlossene Kopfhörer und ein Mikrofon nah am Mund.
- Zum Mithören beim Singen: **Quality** auf **Low Latency**. Zum Mischen: **High Quality**.
- Hör beim Singen **nur die korrigierte Stimme**: Direct Monitoring am Interface aus, **Mix** auf 100 %.

## 1. Installieren

### macOS: Installationspaket (.pkg, empfohlen)

**Paket holen:** Auf der [Releases-Seite](../../../releases) des Projekts bei der neuesten Version die Datei
`OVT-<Version>-macOS.pkg` herunterladen.

**Installieren:** Doppelklick auf das Paket. Ein Paket, das nicht bei Apple notarisiert ist (das gilt auch für dieses),
**blockiert macOS beim ersten Versuch**, wenn es heruntergeladen wurde. So gibst du es frei:

1. Doppelklick. In der Warnung auf **Fertig** klicken, **nicht** auf "In den Papierkorb legen".
2. **Systemeinstellungen > Datenschutz & Sicherheit** öffnen, ganz nach unten scrollen und auf **Dennoch öffnen**
   klicken. Der Knopf erscheint erst, nachdem du den Doppelklick versucht hast.
3. Noch einmal bestätigen und das Passwort deines Macs eingeben.

Danach Logic bzw. Live neu starten.

Tu das nur bei Paketen, deren Herkunft du kennst. Wer stattdessen einzelne `.component`- oder `.vst3`-Ordner
heruntergeladen hat, bekommt den Knopf oft nicht angeboten; dann im Terminal:

    xattr -dr com.apple.quarantine "/Pfad/zu/OVT.component"

Das Paket installiert für alle Benutzer nach `/Library/Audio/Plug-Ins`. Behalte nur **eine** Kopie: entweder die aus
dem Paket oder die selbst gebaute in deinem Benutzerordner, sonst lädt das Programm eventuell die alte.

### Windows (VST3)

`OVT-<Version>-Windows-VST3.zip` von der [Releases-Seite](../../../releases) herunterladen und entpacken. Musikprogramm
schließen, die drei `.vst3`-Ordner komplett nach `C:\Program Files\Common Files\VST3`
kopieren, Programm neu starten. In Ableton Live muss unter **Einstellungen > Plug-Ins** der VST3-Systemordner
eingeschaltet sein. Die Plug-ins sind nicht signiert. Getestet sind sie unter Windows nur automatisch, nicht in Live.
Zum Entfernen die drei Ordner wieder löschen.

### macOS: selbst bauen (nur, wenn du kein Paket hast)

Auf Vorabversionen (Beta) von macOS oder den Entwicklerwerkzeugen ist das Bauen nicht erprobt. Scheitert es am
Intel-Teil, baut `OVT_ARCHS=arm64 bash packaging/build_mac.command` nur für Apple-Chips.

1. Projektordner auf den Mac holen.
2. `packaging/build_mac.command` doppelklicken.
3. Falls Werkzeuge fehlen, sagt das Skript, was zu tun ist:
   - **Apple Command Line Tools** (kostenlos): im Fenster auf "Installieren" klicken, danach das Skript neu starten.
     Sie sollten genügen; scheitert das Bauen trotzdem, Xcode aus dem App Store installieren, einmal öffnen und im
     Terminal `sudo xcode-select -s /Applications/Xcode.app` eingeben.
   - **CMake**: Das Skript kann es selbst in den Projektordner laden (nichts wird systemweit installiert).
4. Beim ersten Mal wird Internet gebraucht (JUCE wird geladen), und das Bauen dauert einige Minuten.

Das Skript installiert nach `~/Library/Audio/Plug-Ins/Components` (Audio Unit) und `~/Library/Audio/Plug-Ins/VST3` und
prüft die Audio Units mit `auval`. Am Ende Logic bzw. Live neu starten.

Kommt der Projektordner aus einem Download (ZIP), kann macOS den Doppelklick blockieren. Dann im Programm "Terminal"
`bash ` tippen (mit Leerzeichen), die Datei ins Fenster ziehen und die Eingabetaste drücken.

**Updates:** Logic merkt sich Plug-ins nach ihrer Versionsnummer. Wenn du eine neue Fassung über eine alte installierst,
gib ihr eine höhere Nummer: `OVT_BUILD_VERSION=1.2.1 bash packaging/build_mac.command` (jeder der drei Teile unter 256).

### Entfernen (macOS)

`packaging/uninstall_mac.command` doppelklicken. Deine eigenen Presets und Projekte bleiben erhalten.

## 2. Wo finde ich OVT?

### Logic Pro

**OVT** (normale Variante): auf der Gesangsspur in einen Platz für **Audio-Effekte** einsetzen und unter den
Audio Units beim Hersteller **Open Vocal Tune** auswählen. Am besten als erstes Plug-in, vor Kompressor, Hall und Echo.

**OVT MIDI** erscheint **nicht** bei den Audio-Effekten, sondern nur dort, wo man ein **Instrument** auswählt:

1. Eine neue Software-Instrument-Spur anlegen.
2. In den Instrument-Platz klicken und in der Gruppe der **MIDI-gesteuerten Effekte** (Audio Units) Open Vocal Tune >
   OVT MIDI wählen.
3. Im Kopf des Plug-in-Fensters das **Side-Chain**-Menü suchen und dort die Gesangsspur wählen: So kommt die Stimme
   ins Plug-in.
4. Die Gesangsspur so einstellen, dass ihr eigenes Signal nicht zu hören ist (Ausgang abwählen), sonst hörst du die
   unkorrigierte Stimme doppelt. Prüfe, ob der Side-Chain dann noch Signal bekommt.
5. Die Zieltöne als MIDI-Region auf der Instrument-Spur aufnehmen oder live spielen.
6. Im Plug-in steht **Tune to** in dieser Variante von Haus aus auf **MIDI**.

**OVT Key**: wie OVT bei den Audio-Effekten, aber auf die Spur mit dem **Beat**.

### Ableton Live

1. Einstellungen > Plug-Ins: "VST3 Plug-In System Folders" bzw. "Audio Units" einschalten.
2. **Rescan** anklicken. Neuere Live-Versionen suchen nicht bei jedem Start von selbst. Hilft das nicht: Rescan mit
   gedrückter Alt-Taste (kompletter Neu-Scan).
3. Unter "Plug-Ins" den Ordner Open Vocal Tune öffnen und OVT auf die Gesangsspur ziehen, OVT Key auf die
   Spur mit dem Beat.

Du brauchst nur eines der beiden Formate. **Für OVT MIDI nimm in Live das VST3:** Laut Nutzerberichten bekommen
Audio-Unit-Effekte in Live kein MIDI.

MIDI in Live verbinden:

1. **OVT MIDI** (VST3) auf die Gesangsspur legen.
2. Eine MIDI-Spur anlegen; dort bei **MIDI To** die Gesangsspur wählen und im Feld darunter **OVT MIDI**.
3. MIDI-Spur scharfschalten (oder Monitor auf "In") und spielen, oder einen MIDI-Clip abspielen.
4. Im Plug-in muss **Tune to** auf **MIDI** stehen (Standard in dieser Variante).

## 3. Schnellstart von Hand (ohne Auto)

1. OVT auf die Gesangsspur setzen.
2. **Voice** passend zur Stimme wählen (Soprano, Alto/Tenor, Low Male; Instrument und Bass Instrument für Instrumente).
3. **Key** und **Scale** des Songs einstellen. Kennst du sie nicht, nimm OVT Key auf dem Beat (Abschnitt 4).
   Ohne Beat: ein Stück singen, den Vorschlag unter **From voice** ansehen und mit **Apply** übernehmen.
4. **Retune speed** nach Geschmack: links "Robot", rechts "Natural". **Transition** macht die Übergänge zwischen den
   Noten weicher.
5. Zum Aufnehmen mit Mithören **Quality** auf **Low Latency**, zum Mischen auf **High Quality** (Abschnitt 9).

Im Auslieferungszustand steht Scale auf Chromatic: Jeder Halbton ist erlaubt, falsche Töne können also auf dem
Nachbarton landen. Mit richtiger Tonart wird das Ergebnis deutlich sicherer.

## 4. OVT Key: die Tonart aus dem Beat

OVT Key hört sich den Beat an und sagt dir Tonart und Stimmung. Am Klang ändert es nichts, und es verzögert
nichts. Es ist **nicht** dasselbe wie OVT MIDI: MIDI ist zum Vorspielen einzelner Zieltöne da.

### Zwei Wege

- **Abspielen:** OVT Key auf die Beat-Spur setzen und den Beat laufen lassen. Die Anzeige wird mit der Zeit
  sicherer. Lass ruhig die ganze Strophe und den Refrain laufen.
- **Datei ziehen:** die Beat-Datei (WAV, AIFF, FLAC oder MP3) auf **Drop your beat here** ziehen oder das Feld
  anklicken. Dafür muss nichts abgespielt werden.

### Was du siehst

| Element | Funktion |
|---|---|
| große Tonart | das Ergebnis, darunter in Worten, wie sicher es ist |
| Could be | die nächstbesten Tonarten, ein Klick übernimmt eine davon |
| Change | Tonart selbst einstellen, wenn du sie besser kennst |
| Klaviatur | welche Töne im Beat wie stark vorkommen |
| Tuning of the beat | Abweichung von der Normstimmung in Cent und als Concert A in Hz |
| Hold | Ergebnis festhalten, während der Song weiterläuft |
| Listen again | alles vergessen und neu hören |
| Vier farbige Quadrate | Farben wählen (Abschnitt 7) |
| Also set Concert A | beim Senden auch die Stimmung mitschicken |
| Send to all OVT plugins | Tonart an alle offenen OVT-Plug-ins schicken |

**Gleiche Töne:** Jede Dur-Tonart hat eine Moll-Schwester mit denselben Tönen (z. B. Ab-Dur und F-Moll). OVT Key
zeigt dir das an. Für die Korrektur ist es egal, welche der beiden du nimmst: Die erlaubten Töne sind dieselben.

**Stimmung:** Manche Beats sind nicht auf 440 Hz gestimmt, etwa mit alten oder schneller abgespielten Samples. Ist die
Abweichung deutlich, schalte **Also set Concert A** ein. Sonst klingt die korrigierte Stimme leicht schief zum Beat.

![OVT Key mit erkannter Tonart](images/key.png)

Nach dem Senden steht unten links, was wann gesendet wurde. Das heißt nur: abgeschickt. Ob die
Tonart angekommen ist, siehst du in OVT selbst: Dort erscheint ein Hinweis.

### In OVT ankommen

- **Key link** (unter Key und Scale, von Haus aus an): OVT übernimmt eine gesendete Tonart sofort und zeigt einen
  Hinweis mit **Undo**. Schalte Key link auf Spuren aus, die ihre eigene Tonart behalten sollen.
- **From beat / From voice:** Unten in der Mitte stehen zwei Quellen. **From beat** kommt von OVT Key,
  **From voice** ist aus deinem Gesang geschätzt. Dem Beat kannst du eher trauen.
- Ein Plug-in, das du erst später öffnest, übernimmt nichts von selbst. Klick dort unter
  **From beat** auf **Use** (gilt für die letzte Sendung der vergangenen 12 Stunden).
- Beim Öffnen eines Projekts wird nichts automatisch geändert.
- Kommt nichts an, stell Key und Scale von Hand ein. Ob das Senden in jedem Musikprogramm durchkommt, ist noch nicht
  in Logic und Live geprüft.

### Wie genau ist das?

Ehrlich: Bei modernen Beats trifft OVT Key in etwa drei von vier Songs die richtigen Töne. In neun von zehn ist
die richtige Tonart unter den ersten drei Vorschlägen. Bei Hip-Hop liegt es eher bei zwei von drei Songs. Vergleich deshalb mit den Ohren und probier die Alternativen
unter **Could be** aus, besonders bei Beats mit wenig Melodie. Ist der Beat verstimmt, schick **Concert A** mit
(**Also set Concert A**). Es gibt eine Tonart pro Song, und es zählen nur die neuesten 6 Minuten.

## 5. Auto

**Auto** hört deiner Stimme kurz zu und stellt das meiste selbst ein.

1. Wenn du einen Beat hast: zuerst die Tonart mit OVT Key senden.
2. Oben links über dem Retune-Regler auf **Auto** klicken.
3. Singen oder die Gesangsspur abspielen (ohne Beat auf dieser Spur). Zum Live-Singen die Spur scharfschalten (**R**)
   oder Input-Monitoring (**I**) einschalten, in Live **Arm** bzw. **Monitor** "In". Auto braucht etwa 5 bis 7 Sekunden hörbare
   Stimme und war in unseren Tests spätestens nach etwa 12 Sekunden fertig. Verschiedene und ein paar lange Töne helfen.
4. Fertig. Auto wendet die Einstellungen **von selbst** an, du musst nichts bestätigen.

Während Auto zuhört, zeigt der Knopf den Fortschritt ("Listening, 58%"). Ein Klick darauf oder auf **Cancel** bricht
ab, dann wird nichts geändert. Kommt kein Ton an: Läuft die Wiedergabe? Liegt die Stimme wirklich auf dieser Spur?

![Auto hört zu](images/auto-listening.png)

Danach steht über der Grafik in einem Satz, was Auto gehört hat, zum Beispiel "Low male voice, F minor from your beat,
light vibrato kept" (tiefe Männerstimme, F-Moll vom Beat, leichtes Vibrato bleibt). Der Knopf heißt dann
**Auto: listen again**, etwa für eine andere Stimme.

![Ergebnis von Auto](images/auto-result.png)

**Die drei Stile** stehen unter dem Auto-Knopf. Du kannst sie nachträglich wechseln, ohne neu zu singen:

| Stil | Klang |
|---|---|
| Natural | unauffällig, die Stimme bleibt lebendig |
| Modern | straff und hörbar gestimmt, lange Töne stehen ruhig, Übergänge sind weich |
| Hard | jede Note rastet ein (Roboter-Effekt) |

Hast du danach von Hand gedreht, bringt ein Klick auf den Stil die Auto-Einstellungen zurück. Eine Tonart oder
Stimmlage, die du selbst korrigiert hast, bleibt beim Stilwechsel erhalten.

**Auto stellt ein:** Voice, Tracking, Key und Scale, Retune speed, Transition, Humanize, Flex, Amount und Natural
(Vibrato). Hast du zu wenig gesungen, um die Stimmlage zu erkennen, bleibt dein **Voice** stehen.

**Auto lässt in Ruhe:** Transpose, Detune, Throat, Formanten, das zugeschaltete Vibrato, Mix, Gain und Quality.
Im Ergebnisfeld wählst du Quality selbst: **Recording** (Aufnehmen, kurze Verzögerung) oder **Mixing** (Mischen, beste
Qualität). Meldet OVT "Delay changed", stopp die Wiedergabe und starte sie neu.

**Woher kommt die Tonart?**

1. Vom Beat: wenn **Key link** an ist und OVT Key in den letzten 2 Stunden gesendet hat (oder du genau diese
   Sendung in diesem Plug-in schon benutzt hast).
2. Sonst aus deiner Stimme, aber nur, wenn das Ergebnis klar genug ist (Sicherheit ab 0,5 auf einer Skala von 0 bis 1).
3. Sonst bleibt deine Tonart stehen. Dann hilft OVT Key auf dem Beat.

**Zurück:** **Undo** im Ergebnisfeld nimmt den **letzten** Auto-Schritt zurück. Hast du danach den Stil gewechselt,
drück es mehrmals. Nach einem Klick auf **Recording** oder **Mixing** nimmt es zuerst diesen zurück, dann Auto. Das
Feld verschwindet nach etwa einer Minute. Hast du inzwischen etwas anderes geändert, ist der Knopf grau; dann gehst du
mit dem Undo-Pfeil in der oberen Leiste Schritt für Schritt zurück.

## 6. Töne von Hand verschieben

Ein Wort sitzt schief, ein Ton soll woanders hin, oder eine gesprochene Stelle wird gestimmt, obwohl sie es nicht soll?
In der Ansicht **Notes** nimmst du einmal auf, was gesungen wurde, siehst es als Blöcke auf einer Zeitleiste und ziehst
einzelne Blöcke nach oben oder unten. Töne, die du nicht anfasst, klingen genau wie vorher. Es wird kein Ton
aufgenommen und kein Timing verändert, nur die Tonhöhe.

![Die Ansicht Notes: Blöcke auf einer Zeitleiste, einige von Hand verschoben, rechts die Regler für den ausgewählten Ton](images/notes.png)

### Schnellstart

1. In **OVT** auf **Notes** klicken (Schalter **Graph | Notes** oben links über der Anzeige).
2. Auf **Record notes** klicken.
3. Den Song in deinem Musikprogramm abspielen, so dass deine Gesangsspur durch OVT läuft. Die Töne erscheinen als
   Blöcke.
4. Stoppen. Einen Block nach oben oder unten ziehen.
5. Nochmal abspielen und anhören.

**Record notes** nimmt keinen Ton auf, nur die Töne. Es gilt für **einen Durchlauf** und schaltet sich dann selbst aus:
wenn der Song stoppt (sobald etwas gesungen wurde), wenn ein Loop von vorn beginnt und sobald du einen Ton änderst,
rückgängig machst oder **Clear** drückst. Ein Durchlauf, in dem niemand singt, ändert nichts. Pausen zwischen den Zeilen
beenden ihn nicht.

**Tipp:** Nimm zuerst deine Stimme in deinem Musikprogramm auf. Spiel sie dann mit eingeschaltetem **Record notes** ab.
Nimm die Töne nicht auf, während die Stimme selbst aufgenommen wird.

### Was die Blöcke bedeuten

| Block | Bedeutung |
|---|---|
| ruhig, schlicht | das Plug-in wählt den Ton nach **Key** und **Scale** |
| Akzentfarbe (rot bei Chrome) mit Markierung in der Ecke | von Hand gesetzt |
| hohl mit gestrichelter Linie, "as sung" | so gelassen, wie du gesungen hast |
| heller Rahmen drumherum | ausgewählt |
| grauer Umriss | von Hand gesetzt, aber **My edits** ist aus oder die Änderungen pausieren |

Der Tonname steht im Block oder daneben, mit Cent, wenn er zwischen zwei Tönen liegt ("Bb +20"). Die dünne graue Linie
zeigt, was du gesungen hast. Bei geänderten und ausgewählten Tönen zeigt eine zweite Linie ungefähr, wie es klingen wird.
Der Streifen unten zeigt die ganze Aufnahme; geänderte Töne fallen dort auf.

### Alle Bedienschritte

| Du willst | Maus | Tasten |
|---|---|---|
| einen Ton auswählen | anklicken | Links / Rechts (vorheriger / nächster), Pos1 / Ende |
| mehrere auswählen | Shift- oder Cmd/Strg-Klick; auf leerer Fläche einen Rahmen ziehen | Shift + Links / Rechts; Cmd/Strg + A für alle |
| auf einen anderen Ton der Skala schieben | Block nach oben oder unten ziehen | Oben / Unten |
| um Cent schieben | beim Ziehen Shift halten | Shift + Oben / Unten (10 Cent) |
| Anfang oder Ende eines Tons verschieben | linke oder rechte Kante ziehen | |
| einen Ton zerschneiden | **Split**, dann an der Schnittstelle klicken; oder Rechtsklick, **Split here** | nach **Split**: Return schneidet den ausgewählten Ton |
| Nachbartöne verbinden | auswählen, **Join** (bei einem Ton: mit dem nächsten) | |
| genau auf den nächsten Ton legen | **Nearest note** | |
| lassen wie gesungen | **As sung** | |
| wieder der Skala folgen (Änderungen zurücknehmen) | Doppelklick oder **Follow scale** | Entf oder Rücktaste |
| Ziehen, Schneiden oder Auswahl abbrechen | | Esc |
| rückgängig / wiederholen | Pfeile in der oberen Leiste | Cmd/Strg + Z; Cmd/Strg + Shift + Z oder Cmd/Strg + Y |
| in der Zeit scrollen | Mausrad, Trackpad oder der Streifen unten | |
| nach oben und unten scrollen | auf den Tonnamen ziehen; Mausrad darüber oder mit Alt | |
| in der Zeit zoomen | **-** / **+**, Cmd/Strg + Mausrad oder mit zwei Fingern | |
| die ganze Aufnahme sehen | **Zoom to fit** (Symbol) | |
| dem Song folgen | **Follow the song** (Symbol); Scrollen bei laufendem Song schaltet es aus | |

Ein Rechtsklick auf einen Ton öffnet ein Menü mit den meisten dieser Punkte. **Clear** löscht Aufnahme und alle Töne
(es fragt vorher, und Rückgängig holt sie zurück). Leertaste und andere Tasten gehen weiter an dein Musikprogramm.

### Retune und Vibrato für einzelne Töne

Sind ein oder mehrere Töne ausgewählt, zeigt das Feld rechts zwei Schieber:

- **Retune speed** (0 bis 400 ms): wie schnell diese Töne gestimmt werden. Links Roboter, rechts natürlich.
- **Vibrato** (-100 bis +100 %): beruhigt (links) oder übertreibt (rechts) das Vibrato in diesen Tönen, zusätzlich zum
  Regler **Natural**.

Beide stehen anfangs auf "as main knob" (wie der Hauptregler). Doppelklick oder das kleine **x** setzt einen Schieber
zurück. Für "as sung"-Töne gibt es beide nicht.

### My edits, große Ansicht

- **My edits** aus: Jeder Ton folgt wieder der Skala, ohne deine Änderungen. Sie bleiben erhalten. Gut zum Vergleichen.
- Das Pfeile-Symbol rechts in der Werkzeugzeile (**Larger notes**) gibt den Tönen mehr Platz; Klaviatur und die meisten
  Regler sind ausgeblendet, bis du erneut darauf klickst (**Smaller notes**).

### Nochmal aufnehmen

Auf **Record notes** klicken und die Stelle noch einmal abspielen. Töne, die du geändert, geteilt oder verbunden hast,
bleiben, wo dasselbe gesungen wird (oder diesmal niemand singt). Wo anders gesungen wird, werden sie neu geschnitten.
Töne, die du nie angefasst hast, werden einfach neu erstellt.

### "The singing no longer matches these notes"

OVT vergleicht, was es hört, mit der Aufnahme. Passt beides nicht mehr zusammen, etwa weil du die Audio-Region
verschoben, das Tempo geändert, einen neuen Take genommen oder ein Preset deines Musikprogramms aus einem anderen Song
geladen hast, **pausieren** deine Änderungen: Geänderte Blöcke werden zu grauen Umrissen und es erscheint die Meldung
"The singing no longer matches these notes, so your edits are paused." (Der Gesang passt nicht mehr zu diesen Tönen,
deshalb pausieren deine Änderungen.) Dann:

- **Move notes to fit** schiebt alle Töne dorthin, wo dieselben Wörter jetzt kommen. Den Knopf gibt es, wenn OVT eine
  klare Verschiebung findet. Du kannst das rückgängig machen.
- **Use anyway** wendet deine Änderungen an, obwohl anders gesungen wird.
- Oder die Töne mit **Record notes** neu aufnehmen.

Es dauert ein paar Sekunden Gesang, bis OVT das merkt, und sehr kurze Stellen können unbemerkt bleiben. Deshalb:

- Hast du den Gesang verschoben, klick auf **Move notes to fit**, bevor du neu aufnimmst. Sonst landen deine Änderungen auf
  den Wörtern, die jetzt dort sind.
- Spiel vor dem Exportieren die geänderte Stelle ein paar Sekunden ab und schau, ob keine Meldung erscheint. Pausieren die
  Änderungen in dem Moment, fehlen sie auch im Export.
- Hast du einen Teil kopiert, zum Beispiel die Hook, und spielst nur die Kopie, kann OVT sie für verschobenen Gesang halten.
  Nimm dann auch die Töne der Kopie auf, statt sie zu verschieben.

### Wo deine Änderungen liegen

Aufnahme und Töne werden **in deinem Song** gespeichert. Sie sind für **A** und **B** gleich, und die Presets von OVT
lassen sie in Ruhe. Speichere dein Projekt wie gewohnt. Presets deines **Musikprogramms** (Plug-in-Presets, Channel
Strips, Racks) enthalten das ganze Plug-in samt Tönen. Ersetzt das Laden deine geänderten Töne, holt **Undo** in OVT sie
zurück.

### Tipps für Rap

- Zoome hinein, bevor du schnelle Zeilen bearbeitest.
- Ein langes Wort oder ein Slide ist oft nur ein Block: mit **Split** teilen und nur den schiefen Teil verschieben.
- Gesprochene Wörter auswählen und auf **As sung** klicken.
- Verschiebe nur, was dich stört. Sehr große Sprünge klingen weniger natürlich.

### Grenzen

- Nur Tonhöhe: Du kannst Töne weder in der Zeit verschieben noch ihre Länge ändern.
- Der Song muss einmal bei eingeschaltetem **Record notes** gelaufen sein, und dein Musikprogramm muss dem Plug-in sagen, wo
  der Song gerade ist.
- Verschiebt oder ändert sich der Gesang danach, pausieren deine Änderungen (siehe oben).
- Deine Änderungen wirken nur, während der Song läuft, nicht bei Stopp oder Bypass.
- Nicht in **OVT MIDI**.
- Bis zu 20 Minuten Gesang können aufgenommen werden; lange Stille zählt nicht mit.

## 7. Alle Bedienelemente

**Bedienung der Regler:** ziehen (hoch/rechts = mehr), mit Umschalttaste fein, Mausrad, Doppelklick = Standardwert,
Rechtsklick für "Reset to default", "Type a value" und das Menü deines Musikprogramms (z. B. Automation).

### Obere Leiste

| Element | Funktion |
|---|---|
| Schriftzug "OVT" | Fenstergröße wählen (70 bis 200 %); die Ecke unten rechts lässt sich auch ziehen |
| Preset-Auswahl und Pfeile | Werks-Presets und eigene Presets; "(edited)" = seit dem Laden verändert |
| Save | eigenes Preset speichern; im Preset-Menü auch löschen und den Preset-Ordner öffnen |
| Vier farbige Quadrate (Appearance) | Farben wählen |
| Undo / Redo (Pfeile) | Schritt für Schritt zurück und vor: eigene Änderungen, Presets, A/B, Auto, gesendete Tonart. Automation zählt nicht |
| A / B, Copy to B/A | zwei Einstellungen vergleichen |
| Bypass | Originalstimme, ohne Sprung im Timing |

### Farben (Appearance)

Der Knopf mit den vier Quadraten oben öffnet die Auswahl. Sie gilt für alle OVT-Fenster, auch OVT Key, und
wird gemerkt. Am Klang ändert sie nichts.

| Farbschema | Aussehen |
|---|---|
| **Chrome** (Standard) | silberne Front, schwarze Anzeigen, rote Akzente |
| Neon | dunkles Blauschwarz mit Pink und Cyan |
| Cobalt | kräftiges Blau, weiße Kappen, Korallenrot |
| Carbon | neutrales Dunkelgrau wie im Dunkelmodus vieler Programme, Eisblau |

![Farbauswahl](images/appearance.png)

Eigene Presets liegen auf dem Mac in `~/Library/Audio/Presets/Open Vocal Tune/OVT`, unter Windows in
`%APPDATA%\Open Vocal Tune\OVT\Presets`, und gelten für OVT und OVT MIDI.

### Anzeige

| Element | Funktion |
|---|---|
| Graph / Notes | zwischen Tonhöhen-Grafik und Tönen von Hand umschalten (Abschnitt 6; nicht in OVT MIDI) |
| Auto, darunter Natural / Modern / Hard | automatisch einstellen und Stil wählen (Abschnitt 5) |
| Retune speed (0 bis 400 ms) | wie fest die gehaltene Note auf dem Ton gehalten wird. 0 = sofort (Roboter-Effekt, aber nur, wenn **Transition** auch auf 0 steht), 20 bis 50 ms klingt straff, höher bleibt natürlicher |
| Tonhöhen-Grafik | breite Linie: gesungen (breiter = lauter); schmale Linie: korrigiert; Blöcke: Zieltöne |
| Notenanzeige | Zielton und Abweichung in Cent ("In tune", "sharp" = zu hoch, "flat" = zu tief). C3 ist das mittlere C |

### Tonart und Eingang

| Element | Funktion |
|---|---|
| Key | Grundton des Songs |
| Scale | Major, Natural Minor, Harmonic Minor, Melodic Minor, Chromatic, Major/Minor Pentatonic, Blues, Dorian, Phrygian, Lydian, Mixolydian, Locrian, Whole Tone, Custom |
| Klaviatur | zeigt die erlaubten Töne; ein Klick schaltet einen Ton an oder aus (stellt auf Custom um) |
| From voice, Apply, runder Pfeil | Tonart-Vorschlag aus dem Gesungenen, übernehmen, neu zuhören (nur Dur und natürliches Moll) |
| From beat | Tonart von OVT Key; **Use** übernimmt sie, "In use" heißt: schon eingestellt |
| Key link | gesendete Tonart sofort übernehmen (Abschnitt 4) |
| Voice | Stimmlage; verhindert Oktavfehler der Erkennung |
| Quality | Low Latency (Aufnehmen), High Quality (Mischen) oder Live (kürzeste Verzögerung); die Verzögerung in ms steht daneben (Abschnitt 9) |
| Tune to (nur MIDI-Variante) | Scale = Tonleiter; MIDI = nur die gehaltenen MIDI-Noten, in genau ihrer Oktave. Standard ist MIDI |

### Correction

| Regler | Funktion |
|---|---|
| Transition (0 bis 400 ms) | wie weich die Tonhöhe zur nächsten Note gleitet. Bei 0 oder einem Wert unter Retune speed geht es so schnell wie Retune speed. In der Automation heißt der Regler "Note Transition" |
| Humanize | lockert die Korrektur bei langen Tönen, kurze bleiben straff |
| Flex | korrigiert nur nahe an einem Ton; Slides und Bends bleiben erhalten |
| Amount | wie viel des Fehlers entfernt wird: 100 % voll, 0 % gar nicht |
| Tracking | wie bereitwillig die Tonhöhe verfolgt wird: höher bei hauchiger Stimme, niedriger wenn Geräusche mitkorrigiert werden |

### Pitch

| Regler | Funktion |
|---|---|
| Transpose (-24 bis +24) | ganze Stimme in Halbtönen verschieben |
| Detune (-100 bis +100 Cent) | Feinstimmung der ganzen Stimme |
| Concert A (415 bis 466 Hz) | Stimmton der Aufnahme; nur ändern, wenn die Instrumente nicht auf 440 Hz stehen |
| Throat (-12 bis +12) | Stimme klingt größer (links) oder kleiner (rechts), ohne die Tonhöhe zu ändern |
| Preserve formants | An: Charakter der Stimme bleibt beim Verschieben. Aus: er wandert mit, wie bei schnellerem oder langsamerem Band |

### Vibrato

| Element | Funktion |
|---|---|
| Vibrato-Form | off, Sine (wie gesungen), Ramp (Sägezahn, Effekt), Square (springt wie ein Triller) |
| Natural (-100 bis +100 %) | vorhandenes Vibrato der Stimme dämpfen (links) oder verstärken (rechts) |
| Rate, Depth, Onset | Tempo, Stärke (Cent) und Einsatzverzögerung des hinzugefügten Vibratos; nur bei gewählter Form |

### Output

| Regler | Funktion |
|---|---|
| Mix | Anteil Original zu korrigierter Stimme, beide zeitgleich |
| Gain (-24 bis +12 dB) | Ausgangslautstärke |

### Werks-Presets

Im Preset-Menü stehen sie nach Gruppen. Nach **Init** kommt gleich die Gruppe **Rap**:

| Rap-Preset | Wofür |
|---|---|
| Trap Lead | harte, deutlich hörbare Trap-Hauptstimme |
| Melodic Hook | gesungene Hook: hart gestimmt, lange Töne bekommen ein leichtes Vibrato |
| Cloud Rap | träumerisch: lange Übergänge von Note zu Note, etwas hellere, kleinere Stimme |
| Dark Drill | dunkle, tiefe Stimme (stellt **Voice** auf Low Male) |
| Rap Verse | Strophen zwischen Sprechen und Singen: Gesprochenes bleibt eher in Ruhe |
| Ad-Libs | Einwürfe auf eigener Spur: sofort gestimmt, ohne Vibrato, kleinere Stimme |
| Low Double | Dopplung eine Oktave tiefer und leiser, auf einer Kopie der Hauptstimme |

Die übrigen: Natural Lead, Transparent Touch, Modern Pop, Hard Tune, Robot Classic, Soft Backing, Low Male Natural,
Soprano Natural, Low Latency Start, Octave Down Double, Deep Voice, Vibrato Tamer, Added Vibrato, Bass Instrument.

Alle Werks-Presets, auch Init, lassen Tonart, Skala, eigene Töne, Concert A und den MIDI-Schalter unverändert.

**Low Latency Start** ersetzt die Klangeinstellungen. Willst du nach Auto nur die Verzögerung verkürzen, stell **Quality**
auf **Low Latency** oder klick im Ergebnisfeld von Auto auf **Recording**.

## 8. Rezepte

Ausgangspunkte, keine Gesetze. Immer zuerst Voice, Key und Scale einstellen.

### Rap, Trap, Cloud Rap

**Drei Dinge vorweg:**

- Trocken und nah am Mikrofon aufnehmen, den Beat nur auf dem Kopfhörer.
- Bei diesem Stil ist die **richtige Tonart** wichtiger als jede andere Einstellung.
- Bei Trap-Beats den Vorschlag von OVT Key mit den Ohren prüfen und auch **Could be** ausprobieren.

**Trap:**

1. Tonart mit **OVT Key** aus dem Beat holen und senden.
2. Auf der Hauptstimme Preset *Trap Lead* (Retune 1 ms, Transition 40 ms, Natural -40 %, Throat -0,5).
3. Ad-Libs auf eine **eigene Spur**, dort Preset *Ad-Libs*.
4. Für mehr Gewicht: die Hauptstimme auf eine zweite Spur kopieren, dort Preset *Low Double* (eine Oktave tiefer) und
   leise darunter mischen.

**Cloud Rap:**

1. Preset *Cloud Rap* (Retune 3 ms, Transition 160 ms, Natural -50 %, Throat +0,7).
2. In Logic bzw. Live **hinter** OVT einen langen Hall und ein Echo im Tempo des Songs einsetzen.
3. Dopplungen aufnehmen und eine nach links, eine nach rechts legen.

Hall, Echo und Dopplungen gehören zu diesem Klang, kommen aber nicht von der Tonhöhenkorrektur. OVT hat selbst
keinen Hall und kein Echo.

**Strophe, halb gesprochen:** Preset *Rap Verse* (Retune 10 ms, Transition 60 ms, Flex 35 %, Amount 95 %,
Tracking 60 %). **Flex** korrigiert nur, was schon nahe an einem Ton liegt. Gesprochenes und Gleiten zwischen den Tönen
bleiben dadurch eher so, wie du es machst. Auch **Auto** im Stil **Natural** lässt gesprochene Stellen weitgehend in
Ruhe und fängt vor allem gehaltene Töne ein.

**Genuschelt, tief oder knarzig:** **Voice** auf **Low Male** stellen. Wird die Stimme nicht zuverlässig erfasst,
**Tracking** höher drehen. Werden Geräusche mitkorrigiert, niedriger.

**Freestyle ohne klare Tonart:** Ohne gesendete Tonart vom Beat behält **Auto** deine Tonart, wenn es aus deiner Stimme
keine klar genug heraushört. Stell Key und Scale dann von Hand ein oder hol sie mit OVT Key aus dem Beat.

**Sehr schnelle Zeilen** (6 bis 8 Töne pro Sekunde): Die Übergänge werden von selbst kürzer. Verschmieren die Töne
trotzdem, **Transition** herunterdrehen (bei *Cloud Rap* steht es hoch).

### Andere Stile und Aufnehmen

**Natürlich** (man soll es nicht hören): Preset *Natural Lead* (Retune 45 ms, Humanize 40 %, Flex 15 %). Noch dezenter:
*Transparent Touch* (90 ms, Humanize 50 %, Flex 40 %, Amount 80 %).

**Moderner Pop** (straff und hörbar gestimmt, lange Töne stehen ruhig, Übergänge sind weich): Stil **Modern** in Auto, oder Preset *Modern Pop* (Retune 3 ms,
Transition 80 ms). Das glättet auch echtes Vibrato: Soll es bleiben, Humanize aufdrehen oder *Natural Lead* nehmen.
Retune speed bestimmt, wie fest die gehaltene Note sitzt. Klingen die Wechsel zwischen den Noten zu
hart, dreh **Transition** höher als Retune speed, bis die Schritte weich genug sind. Wackelt ein langer Ton, Retune
speed etwas kleiner stellen. Wirkt er starr, Humanize erhöhen.

**Hard Tune:** *Hard Tune* (Retune 0 ms). Humanize, Flex und Transition auf 0, richtige Skala wählen; eine Pentatonik macht die
Sprünge deutlicher. *Robot Classic* nimmt zusätzlich das Vibrato weg und lässt die Formanten mitwandern.

**Aufnehmen mit Mithören:**
1. **Quality** auf **Low Latency**. Nach Auto geht das auch mit **Recording** im Ergebnisfeld. Das Preset
   *Low Latency Start* ist nur zum Anfangen ohne eigene Klangeinstellungen gedacht, weil es diese ersetzt. Nimm **Live** nur, wenn dich die Verzögerung stört.
2. Puffergröße im Musikprogramm klein stellen (64 oder 128 Samples; bei Knacksern eine Stufe höher).
3. Kabelkopfhörer verwenden, kein Bluetooth.
4. Andere Plug-ins mit Verzögerung auf der Spur und auf den Bussen ausschalten.
5. Nur die korrigierte Stimme hören: Direct Monitoring am Interface aus, **Mix** auf 100 %. Trockene und korrigierte
   Stimme zusammen klingen hohl (Kammfilter), in jedem Quality-Modus.
6. Siehe unten zu Logics Low-Latency-Modus.

## 9. Latenz

Die Verzögerung hängt von Voice und Quality ab. Der genaue Wert steht im Plug-in bei **Quality**. Ungefähr, bei
48 kHz (OVT Key verzögert nicht):

| Voice | Live | Low Latency | High Quality |
|---|---|---|---|
| Soprano | 2,5 ms | 8 ms | 19 ms |
| Alto/Tenor | 2,5 ms | 8 ms | 24 ms |
| Low Male | 2,5 ms | 9 ms | 32 ms |
| Instrument | 2,5 ms | 8 ms | 28 ms |
| Bass Instrument | 2,5 ms | 20 ms | 46 ms |

**Welcher Modus?**

- **Low Latency** ist die Empfehlung zum Aufnehmen.
- **High Quality** ist zum Mischen.
- **Live** nimmst du nur, wenn dich die Verzögerung beim Singen stört. Er klingt etwas rauer, vor allem bei tiefen
  Stimmen und großen Tonsprüngen.

**Wichtig:** Die Zahlen sagen, wann der **Ton** ankommt. Eine neue Note zu erkennen dauert länger und hängt von der
Stimme ab. Bis die Tonhöhe innerhalb von 50 Cent bleibt: etwa 6–10 ms bei Sopran, 10–17 ms bei Alt/Tenor, 15–27 ms bei
einer tiefen Männerstimme, 11–21 ms bei einem Instrument und 20–46 ms bei einem Bass-Instrument. Die **Retune-Zeit**
kommt dazu. Bei 0 ms ist die Erkennung die ganze Wartezeit. Bei 20 ms sind danach 63 % des restlichen Fehlers weg.

In **Live** folgen Vibrato und Bewegungen von etwa einem Halbton einem neueren Blick auf die Tonhöhe, damit die
Korrektur zu dem Klang passt, der schon spielt. Die angezeigte Verzögerung bleibt 2,5 ms. Größere Sprünge warten weiter
auf die bestätigte Tonhöhe. Ein kürzeres Fenster bleibt ein paar Millisekunden auf einem Ton zwischen den beiden sitzen,
und dem zu folgen würde den Sprung verschmieren.

Dazu kommen Puffer und Wandler deines Audio-Interfaces. Beim Abspielen gleicht das Musikprogramm die Verzögerung aus.

- **Nach dem Ändern von Voice oder Quality die Wiedergabe stoppen und neu starten**, damit der Ausgleich wieder stimmt.
  Das gilt auch für Presets und A/B, die diese Werte ändern.
- **Logic, Low-Latency-Modus:** Logic umgeht dabei **stillschweigend** Plug-ins, deren Verzögerung über dem
  eingestellten Grenzwert liegt. Du hörst dann keine Korrektur. Abhilfe: den Modus ausschalten, den Grenzwert in den
  Audio-Einstellungen erhöhen oder in OVT Low Latency oder Live wählen.
- **Live:** Die Option "Reduced Latency When Monitoring" kann mitgehörte Spuren gegenüber dem Rest verschoben
  erscheinen lassen.

## 10. Problemlösung

**Auto bleibt bei "waiting for your voice".**
Wiedergabe starten oder ins Mikrofon singen, und prüfen, ob die Stimme auf dieser Spur ankommt. Singst du live, muss die
Gesangsspur in Logic scharfgeschaltet (**R**) oder das Input-Monitoring (**I**) an sein, in Live **Arm** oder
**Monitor** auf "In". Sonst kommt beim Plug-in nichts an.

**OVT Key zeigt "No key yet" oder liegt daneben.**
Länger laufen lassen oder die Datei ins Fenster ziehen. Nur Schlagzeug reicht nicht. Vorschläge unter "Could be"
ausprobieren oder mit "Change" selbst einstellen.

**Die gesendete Tonart kommt nicht an.**
Ist "Key link" an? Sonst unter "From beat" auf "Use" klicken oder Key und Scale von Hand einstellen.

**Die Stimme springt eine Oktave tiefer.**
Meist Übersprechen aus dem Kopfhörer oder Geräusche. Kopfhörer leiser, trocken neu aufnehmen, Voice passend wählen.

**OVT taucht in Logic nicht auf.**
Logic beenden und neu starten. Sonst den **Plug-in-Manager** von Logic öffnen, OVT markieren und erneut prüfen
lassen (Zurücksetzen und neu scannen). Hilft das nicht, den Mac neu starten. OVT MIDI suchst du bei den
Instrumenten, nicht bei den Effekten.

**OVT taucht in Live nicht auf.**
Plug-in-Ordner in den Einstellungen einschalten, Rescan, notfalls Rescan mit Alt-Taste.

**Nach einem Update ändert sich nichts.**
Höhere Versionsnummer verwenden (siehe Installieren) und doppelte Kopien in `/Library` und `~/Library` entfernen.

**macOS blockiert die Datei ("kann nicht geöffnet werden").**
Siehe Installieren: "Dennoch öffnen" bzw. `xattr`.

**Keine Korrektur hörbar.**
Bypass aus? Mix und Amount auf 100 %? Steht **Scale** noch auf **Chromatic**? Stimmt die Skala? Retune speed nicht zu langsam? Logic-Low-Latency-Modus aus?
In der MIDI-Variante bei "MIDI": Ohne gehaltene Note gibt es kein Ziel.

**In der Ansicht Notes erscheinen keine Töne.**
Leuchtet **Record notes** und läuft der Song wirklich? Spielt deine Gesangsspur (die mit OVT) an der Stelle etwas? "No notes
found": eine Stelle aufnehmen, an der jemand singt, mit der passenden **Voice**. "Notes need the position in the song":
Dein Musikprogramm sagt Plug-ins nicht, wo der Song ist, dort gehen Töne von Hand nicht.

**Ich höre meine Änderungen nicht.**
Song abspielen (bei Stopp wirken sie nicht). **My edits** an, **Bypass** aus, **Mix** auf 100 %. Steht da, dass der
Gesang nicht mehr passt? Dann **Move notes to fit** oder **Use anyway**, oder die Töne neu aufnehmen (Abschnitt 6). In
Logic den Low-Latency-Modus prüfen (Abschnitt 9). Wirkt das Timing verschoben: stoppen und neu starten.

**OVT MIDI reagiert nicht auf Noten.**
Prüfen, ob "Tune to" auf MIDI steht, und das Routing aus Abschnitt 2 prüfen.

**Töne springen in die falsche Oktave oder auf falsche Noten.**
Voice passend wählen, Key und Scale prüfen, Tracking senken. Übersprechen (Playback im Mikrofon) und Hall vor dem
Plug-in vermeiden. Akkorde und mehrere Stimmen gleichzeitig kann OVT nicht korrigieren.

**Die eigene Stimme klingt beim Mithören hohl oder blechern.**
Du hörst trockene und korrigierte Stimme gleichzeitig. Direct Monitoring aus, Mix auf 100 %.

**Timing wirkt verschoben.**
Wiedergabe stoppen und neu starten.

**Build-Fehler.**
Das Protokoll liegt in `build-mac/build.log`, die Prüfprotokolle in `build-mac/auval-*.log`.

## 11. Für Entwickler: weitergeben und CI

- Installationspaket: `bash packaging/make_pkg.sh` (nach dem Bauen). Es verlangt mindestens die macOS-Version, für die
  gebaut wurde. Mit Apple-Developer-Konto signieren und notarisieren über `OVT_APP_SIGN_ID`, `OVT_INSTALLER_SIGN_ID` und
  `OVT_NOTARY_PROFILE` (vorher `OVT_APP_SIGN_ID` auch beim Bauen setzen).
- Windows und Linux baut man mit CMake, siehe README.
- GitHub Actions: Ein Push auf `main` baut Linux, mit `[mac]` in der Commit-Nachricht stattdessen macOS; reine
  Doku-Änderungen bauen nichts. Von Hand (Actions > build > Run workflow) baut alle Systeme oder ein gewähltes. Die
  Ergebnisse liegen als Artefakte beim Lauf. Ohne Tag entsteht die macOS-Versionsnummer aus
  `CMakeLists.txt` und der Laufnummer.
- Release: einen Tag `v<Version>` pushen, der zur Version in `CMakeLists.txt` passt. Die CI baut alle drei Systeme und
  veröffentlicht ein GitHub-Pre-Release mit Mac-Paket, Windows-ZIP und Prüfsummen; der Text kommt aus `CHANGELOG.md`.
- Wer OVT weitergibt, muss auch den Quellcode zugänglich machen (README, "Lizenz").
