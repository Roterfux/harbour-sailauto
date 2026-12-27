# Plan: SailAuto stabiler machen

Stand 0.90.2, Schritt 1 bis 3 sind gebaut. Ziel: Die Verbindung zum Auto bleibt stehen, egal was Netz, andere Apps
oder Adapter tun. Und wenn doch etwas ausfällt, steht der Grund im Protokoll.

## Was vor Schritt 1 fehlte

| Befund | Beleg |
|---|---|
| Ein Absturz hinterlässt keine Spur | Kein Signal-Handler im Code |
| Ein Hänger der App fällt nicht auf | Der Wächter in `session.cpp` erkennt nur, dass das **Auto** schweigt |
| Andere Apps können SailAuto anhalten | 23 Stellen mit `QDBus::Block`, Wartezeit bis 5 s, teils jede Sekunde abgefragt. Sitzung, Bild und Antworten ans Auto laufen im selben Thread |
| `ping timeout` im Simulator, mehrmals gesehen (108 bis 122 s) | War ein Fehler im Simulator, siehe Schritt 2 |
| Die CI prüft nur die Dienste | Verbindung, Bild, Touch, OBD und Fahrzeugdaten testet nur der Simulator von Hand |

## Schritte

Reihenfolge nach Nutzen: erst messen, dann reparieren, dann absichern.

### 1. Sehen, was passiert (0.87) – gebaut, Testfahrt steht aus
- **Hänger-Melder**: Steht die Hauptschleife länger als 500 ms, kommt eine Zeile ins Protokoll, mit Dauer und letzter Aufgabe.
- **Absturz-Spur**: Bei einem Absturz Signal, Version und Rücksprungadressen in eine Datei schreiben. Beim nächsten Start ins Protokoll übernehmen.
- **Sitzungs-Bilanz** am Ende jeder Fahrt: längster Hänger, Verbindungsabbrüche mit Grund, gescheiterte Anfragen je Dienst.
- Fertig, wenn: ein absichtlicher Hänger und ein absichtlicher Absturz im Test richtig im Protokoll stehen. **Erfüllt**, prüft die CI vor jedem RPM.
- Erste Messung im Simulator: Friert der Player ein, steht SailAuto mehrfach hintereinander bis zu 2 s („Musik: Player abfragen“).
- Adressen aus einem Absturz lesbar machen: `tools/absturz.sh <Datei .debug.xz vom selben Release> < Protokoll`.

### 2. Nichts darf die Hauptschleife anhalten (0.88) – gebaut, Testfahrt steht aus
- Alle Fragen an andere Programme laufen im Hintergrund (`src/net/dbusasync.h`): Player, Anrufe, Pure Maps, Telefonstatus, SMS, OBD über BLE, Bluetooth-Adresse, Ambience-Farbe, yt-dlp-Version.
- Wer nicht antwortet, behält seine letzten Werte. Ein stummer Player wird 10 s in Ruhe gelassen.
- Fertig, wenn: eine Gegenstelle, die nie antwortet, im Test keinen Hänger über 500 ms auslöst. **Erfüllt**, prüft die CI vor jedem RPM: längste Pause 10 ms, vorher bis 2 s.
- Bleibt blockierend: die Version von droidmedia (`rpm -q`), einmal pro App-Start vor dem ersten Bild. Dazu PulseAudio beim Umleiten des Tons (`audiorouter.cpp`). Beides meldet der Hänger-Melder, wenn es lange dauert.
- `ping timeout`: **geklärt, kein Fehler von SailAuto.** Der Simulator las und schrieb sein TLS-Objekt gleichzeitig aus zwei Threads. Ab und zu starb dabei sein Empfangs-Thread, danach zählte er keine Antworten mehr. Einzeln nachgestellt: ohne Sperre 2 von 2 Läufen mit genau diesem Fehler, mit Sperre keiner in 312.000 Lesevorgängen. In `tools/hu_sim.py` behoben.
- Speicher in einer 8-Minuten-Fahrt im Simulator: steigt von 40 auf 231 MB und bleibt ab Minute 4 genau dort. Kein Leck zu sehen; Stunden prüft erst der Dauerlauf in Schritt 3.

### 3. Automatisch prüfen, vor jedem RPM – gebaut
- `tests/fahrt.py` startet die ganze App gegen den Auto-Simulator, jede Testfahrt mit eigenem Ordner, D-Bus und Port. Ohne grünes Ergebnis gibt es kein RPM.
- Testfahrten: Rundgang über alle Seiten mit Trennen und neu Verbinden, Netz weg, Server nimmt an und antwortet nie, Apps stumm, BLE-Adapter stumm, 40 s wildes Tippen, Kabel dreimal mitten im Bild gezogen.
- Geprüft wird: Antwort ans Auto unter 1 s, kein Hänger über 500 ms, Video ohne Fehler, jeder Tipp ändert das Bild, App läuft durch und endet sauber.
- Dieselben Fahrten laufen zusätzlich mit ASan/UBSan (`CONFIG+=asan`).
- Dauerlauf jede Nacht, wenn es seit gestern etwas Neues gibt (`.github/workflows/dauerlauf.yml`): 2 Stunden, der Speicher darf im letzten Viertel höchstens 10 % + 15 MB über dem zweiten liegen.
- Gegenprobe gemacht: ein Absturz, 2,5 s Stillstand und ein absichtlicher Zugriff auf freigegebenen Speicher fallen jeweils auf.
- Nicht abgedeckt: Antwortet `connman` oder `ofono` nicht, wartet Qt selbst beim Start der App darauf (gesehen im Test, liegt nicht in unserem Code).

### 4. Netz bei schwachem Empfang – erledigt (0.93.0)
- Zeitgrenze, Rangfolge und Pause nach einem Fehler stehen an einer Stelle: `watch()`, `mustWait()` und `Pause` in `src/net/services.h`. Neue Abrufe gehen immer durch `watch()`.
- Rang: 1. Route, Suche, Spritpreise, Rastplätze. 2. Wetter, Blitzer, Verkehr, Tempolimit. 3. Kartenbilder. Läuft etwas vom ersten Rang, fängt der Rest nicht an. Bei schwachem Netz werden laufende Kartenbilder dafür abgebrochen und danach neu geholt.
- Schwach heißt: Das Telefon meldet 2G ohne WLAN, oder eine Kachel brauchte zuletzt über 6 s.
- Die Zeitgrenze zählt nur ohne Fortschritt, höchstens das Vierfache insgesamt.
- Das letzte Wetter liegt am Telefon und gilt 3 Stunden im Umkreis von etwa 30 km, mit Uhrzeit. Unwetterwarnungen bleiben bei einem Netzfehler stehen, bis sie ablaufen.
- Geprüft von `weakNet()` im Selbsttest (`--weaknet` nur dieser Teil) und der Testfahrt `netz_schwach`.

### 5. Code aufteilen (laufend, nur wo ohnehin geändert wird)
- Erledigt (0.93.1): Radio und Musik. `carscreen_radio.cpp`, `carscreen_music.cpp`, `controller_radio.cpp`, `controller_music.cpp`. Gemeinsame Zeichenhelfer stehen in `carscreen_p.h`.
- `carscreen.cpp` und `controller.cpp` haben noch je gut 4000 Zeilen. Weitere Teile kommen dran, wenn dort etwas geändert wird: Wetter, Telefon, Video, Nachrichten, Navigation.
- Ein Umzug ändert nichts am Verhalten: erst nur verschieben, eigener Commit, danach ändern. Geprüft wird, dass keine Zeile fehlt und alle Seiten bildgleich sind.

## Regeln bis dahin
- Bis Schritt 3 fertig ist: Fehler vor neuen Funktionen.
- Jeder Fehler aus einem Auto-Protokoll bekommt zuerst einen Test, der ihn zeigt, dann die Korrektur.
- Nach jedem Schritt eine Fahrt mit Protokoll, erst dann der nächste.

## Was nur das Auto zeigen kann
Verhalten der VW-Einheit, USB-Wackler, Ton über das Auto, echter Empfang. Das bleibt bei Testfahrten.
