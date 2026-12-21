# Themes im Auto – Plan

## Stand

- **Farben**:
  - `carscreen.cpp` hat drei feste Paletten: Nacht, dunkel und hell, jeweils mit `bg`, `panel`, `panelPressed`, `text`, `dim` und `accent`.
  - Daneben gibt es rund 67 einzelne `QColor(...)`-Werte direkt im Zeichencode, zum Beispiel für Rot/Grün bei Tempo und Tank, Spiele, Radio-Karte und Banner.
- **Karte**:
  - `mapview.cpp` und `vectormap.cpp` haben je eine Tag- und eine Nacht-Gestaltung, mit 42 bzw. 17 festen Farben.
- **Einstellung** `ui/theme`:
  - Sie regelt nur, *wann* hell oder dunkel gilt: automatisch, immer hell, immer dunkel, Sonnenstand oder Auto.
  - Sie regelt nicht, *wie* es aussieht.

## Ziel

Mehrere Looks zur Wahl, jeder mit einer Tag- und einer Nachtvariante. Der Hell/Dunkel-Automatismus bleibt wie er ist.

## Vorschlag Looks

| Name | Tag | Nacht | Idee |
|----|----|----|----|
| **Standard** | heutiges Hell | heutiges Dunkel | bleibt Standard |
| **VW Blau** | hellgrau, Akzent VW-Blau (0,110,200) | schwarz, Akzent Eisblau | passt zum MIB2-Rahmen |
| **Kontrast** | weiß/schwarz, Akzent Gelb | schwarz/weiß, Akzent Gelb | Sonne, ältere Augen; größere Schrift-Mindestgröße |
| **OLED Schwarz** | wie Standard | echtes Schwarz, Text gedimmt grau, Akzent Rot | nachts minimal blenden |
| **Sailfish** | Ambience-Farben des Telefons (Highlight, Hintergrund) | dunkel mit Ambience-Highlight | übernimmt `Theme.highlightColor` vom Telefon |
| **Retro** | beige, Akzent Orange | dunkelbraun, Akzent Bernstein | Spaß |

Zusätzlich zu jedem Look:

- **Akzentfarbe frei**: Farbwähler am Telefon, sie überschreibt den Akzent.
- **Schriftgröße**: normal oder groß. Das wirkt auf `drawFit`-Mindestgrößen und Zeilenhöhen.

## Umbau (Schritte)

1. **Palette erweitern**:
   - `struct Theme { bg, panel, panelPressed, text, dim, accent, good, warn, bad, mapLand, mapWater, mapRoad, mapRoute, … }`
   - Pro Look gibt es zwei Instanzen, Tag und Nacht.
   - Die Looks liegen als Tabelle in `src/video/themes.cpp`.
2. **Feste Farben ersetzen**:
   - Alle `QColor(...)` in carscreen, mapview und vectormap auf Theme-Felder umstellen.
   - Rot, Grün und Gelb werden zu `bad`, `good` und `warn`.
   - Die Seiten nacheinander umstellen und für jede im Simulator ein Vorher/Nachher-Bild machen (`walk.sh`).
3. **Einstellungen**:
   - `ui/look` (Name), `ui/accent` (Farbe, leer = vom Look), `ui/fontScale` (1.0 oder 1.2).
   - Telefon unter Ziele & Anzeige: Auswahlliste mit kleiner Vorschau. Die Vorschau zeichnet ein CarScreen-Bild in 400×240 als QImage nach QML.
4. **Karte**:
   - Vektor-Stil pro Look: Land, Wasser, Straßen und Route.
   - Die Rasterkarte bleibt, im Nachtmodus wird sie wie heute invertiert und abgedunkelt.
5. **Kontrast prüfen**: Für jede Palette das WCAG-Kontrastverhältnis von Text zu Hintergrund berechnen, mindestens 4,5:1. Dafür kommt ein kleiner Test in `tools/`.
6. **Sailfish-Ambience**: Highlight-Farbe über D-Bus oder dconf (`/desktop/jolla/theme/color/highlight`) lesen. Bei einem Wechsel der Ambience wird live umgefärbt.

## Aufwand

- Schritt 1 und 2 sind der Hauptteil, viel Fleißarbeit in carscreen.cpp. Das sind etwa 2 Versionen.
- Schritt 3 bis 6 sind je klein.
- Risiko: Seiten mit Sonderfarben (Spiele, Radio-Karte, Wetter-Icons) brauchen Einzelprüfung.

## Offene Fragen

- Welche Looks willst du wirklich (alle, oder 2–3)?
- Soll die Ambience-Farbe des Telefons Standard sein?
- Soll das Logo des Radiosenders die Akzentfarbe der Radio-Karte färben (dynamisch)?
