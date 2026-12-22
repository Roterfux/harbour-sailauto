# TuneBridge ↔ SailAuto: Steuerung aus dem Auto

> **English summary for the TuneBridge developer:** SailAuto (Android Auto
> bridge for Sailfish) wants to remote-control TuneBridge from the car instead
> of re-implementing it. Needed in TuneBridge: set
> `supportedUriSchemes: ["tunebridge"]` on the Amber `MprisPlayer` and handle
> `OpenUri` for four URIs (`list`, `search`, `play`, `fetch`, table below).
> `search` writes its result to `~/.local/share/harbour-tunebridge/car-search.json`
> (same track format as `favourites.json`, incl. `cover`). Playback, queue,
> Spotify matching and covers (`mpris:artUrl`) stay entirely in TuneBridge.
> About 60 lines of QML/JS; nothing else changes.

SailAuto (Android-Auto-Brücke) zeigt im Auto TuneBridges Listen und eine Suche.
**TuneBridge spielt selbst** (eigene Warteschlange, Cover, Spotify-Songs,
Online-Suche); SailAuto schickt nur Befehle. Ohne diese Erweiterung geht aus
dem Auto nur das Anzeigen der Listen (ab SailAuto 0.52).

Weg: MPRIS `OpenUri` mit dem Schema `tunebridge:`. Kein neuer D-Bus-Dienst nötig,
Amber.Mpris kann das schon.

## TuneBridge: was einbauen

1. Am `MprisPlayer` in `qml/harbour-tunebridge.qml`:

   ```qml
   supportedUriSchemes: ["tunebridge"]
   onOpenUriRequested: appWindow.carOpen(url.toString())
   ```

   SailAuto erkennt die Erweiterung an `SupportedUriSchemes` (enthält
   `tunebridge`) und nutzt sie nur dann.

2. `carOpen(uri)` (Werte sind URL-kodiert, `decodeURIComponent`):

   | URI | Was TuneBridge tun soll |
   |---|---|
   | `tunebridge:list?kind=K&id=I&start=N` | Liste laden wie beim Antippen auf der Startseite (`kind` wie in `library()`: `saved`, `favs`, `recent`, `liked`, `playlist`, `album`; `id` leer bei saved/favs/recent), dann ab Song `N` (0-basiert) abspielen. Ohne Spotify: die am Telefon gespeicherte Kopie (`list-<kind>-<id>.json`). |
   | `tunebridge:search?q=TEXT` | Online suchen (wie die Suchseite, `backend.search`), Ergebnis merken und **nach** `car-search.json` im Datenordner schreiben (siehe unten). Nicht abspielen. |
   | `tunebridge:play?source=search&start=N` | Die gemerkte Suche ab Song `N` als Warteschlange abspielen. |
   | `tunebridge:fetch?kind=K&id=I` | (ab SailAuto 0.32) Liste laden wie beim Öffnen (Spotify), **nicht** abspielen, und die Kopie `list-<kind>-<id>.json` schreiben wie sonst beim Öffnen. SailAuto wartet bis 25 s darauf und zeigt dann die Songs. Für Listen, die am Telefon noch nie geöffnet wurden. |

   | `tunebridge:favorite?artist=A&title=T` | (ab SailAuto 0.83, Herz im Radio) Lied `A – T` online suchen, den besten Treffer in die Favoriten legen (`favourites.json`, wie beim Herz in TuneBridge; bei angemeldetem Spotify auch „Lieblingssongs“, wenn das Herz das sonst tut). Ist es schon drin: nichts tun. Nicht abspielen. SailAuto liest danach `favourites.json` und meldet „gespeichert“, sobald Titel und Künstler passen. |

   Unbekanntes einfach ignorieren.

   Cover: Beim Abspielen wie bisher `mpris:artUrl` in den MPRIS-Metadaten
   setzen (macht TuneBridge schon) – das Auto zeigt es. In `car-search.json`
   bitte `cover` je Song füllen, sonst bleibt die Trefferliste ohne Bild.

3. `car-search.json` (in `~/.local/share/harbour-tunebridge/`, atomar wie
   `_write`):

   ```json
   {"query": "TEXT", "tracks": [ {"id": "...", "title": "...", "artists": "...",
     "album": "...", "cover": "https://...", "ms": 215000}, ... ]}
   ```

   `query` genau wie empfangen (dekodiert). Gleiches Track-Format wie
   `favourites.json`. SailAuto wartet bis 20 s auf die Datei (neuer als die
   Anfrage, passende `query`).

## Testen am Telefon

TuneBridge meldet sich je nach Version als `org.mpris.MediaPlayer2.tunebridge`
oder mit Anhang (z. B. `org.mpris.MediaPlayer2.tunebridge.instance994`).
SailAuto findet beides. Für die Tests den echten Namen holen:

```bash
TB=$(dbus-send --session --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ListNames | grep -o 'org.mpris.MediaPlayer2.tunebridge[^"]*' | head -1); echo $TB
```

Muss `"tunebridge"` enthalten (sonst fehlt die Erweiterung, wie bei
TuneBridge-Versionen bis heute):

```bash
dbus-send --session --print-reply --dest=$TB /org/mpris/MediaPlayer2 org.freedesktop.DBus.Properties.Get string:org.mpris.MediaPlayer2 string:SupportedUriSchemes
```

```bash
dbus-send --session --print-reply --dest=$TB /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player.OpenUri string:"tunebridge:search?q=queen"
```

```bash
cat ~/.local/share/harbour-tunebridge/car-search.json
```

```bash
dbus-send --session --print-reply --dest=$TB /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player.OpenUri string:"tunebridge:play?source=search&start=0"
```

## SailAuto-Seite (fertig ab 0.23.0)

- Liste im Auto antippen → `tunebridge:list?...&start=N`, „Abspielen“ → `start=0`.
- „TuneBridge: Suchen“ → Tastatur (nur im Stand) → `tunebridge:search?q=` →
  Ergebnisse aus `car-search.json` → Antippen → `tunebridge:play?source=search&start=N`.
- Läuft TuneBridge nicht, startet SailAuto es (ab 0.50) und wartet auf die
  Erweiterung.
- Ab SailAuto 0.52 ist SailAuto nur noch Fernbedienung: kein eigener Player,
  keine eigene Suche für TuneBridge. Fehlt die Erweiterung, zeigt das Auto
  „Update nötig“. TuneBridge hat sie ab 0.9.17.
