# Plan: SailAuto stabiler machen

Stand 0.88.0, Schritt 1 und 2 sind gebaut. Ziel: Die Verbindung zum Auto bleibt stehen, egal was Netz, andere Apps
oder Adapter tun. Und wenn doch etwas ausfällt, steht der Grund im Protokoll.

## Was vor Schritt 1 fehlte

| Befund | Beleg |
|---|---|
| Ein Absturz hinterlässt keine Spur | Kein Signal-Handler im Code |
| Ein Hänger der App fällt nicht auf | Der Wächter in `session.cpp` erkennt nur, dass das **Auto** schweigt |
| Andere Apps können SailAuto anhalten | 23 Stellen mit `QDBus::Block`, Wartezeit bis 5 s, teils jede Sekunde abgefragt. Sitzung, Bild und Antworten ans Auto laufen im selben Thread |
| `ping timeout` im Simulator, 2-mal gesehen (108 s und 118 s) | Zwei Pings blieben offen, also etwa 4 s keine Antwort. Beide Male lief der Test mit dem stummen BLE-Adapter. Ursache nicht bewiesen; Verdacht: blockierender Aufruf in `obd.cpp` (bis 3 s) |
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
- `ping timeout`: Der Verdacht „blockierender Aufruf in `obd.cpp`“ hat sich **nicht** bestätigt. Eine Fahrt mit 2 offenen Pings hatte keinen Hänger ab 500 ms. Der Simulator misst jetzt mit, wie lange eine Antwort dauert und wie lange er selbst nicht liest.
- Neu aufgefallen: Der Speicher wächst in einer 200-s-Fahrt im Simulator von 40 auf 235 MB. Ob er danach stehen bleibt, klärt der Dauerlauf in Schritt 3.

### 3. Automatisch prüfen, vor jedem RPM (0.90)
- Den Auto-Simulator in die CI: Verbindung, Bild, Touch auf jeder Seite, Trennen und neu Verbinden.
- Störfälle dazu: Netz weg, Server hängt, BLE-Adapter stumm, TuneBridge antwortet nicht, Kabel mitten im Bild gezogen.
- Ein Lauf mit Speicher-Prüfung (ASan/UBSan).
- Dauerlauf, einmal pro Nacht: 2 Stunden Fahrt, der Speicherverbrauch darf nicht wachsen.
- Fertig, wenn: jeder Störfall ohne `ping timeout` durchläuft.

### 4. Netz bei schwachem Empfang (0.91)
- Die Regeln liegen heute in jeder Klasse einzeln (Zeitgrenze, Pause nach Fehler, neuer Versuch). Eine gemeinsame Stelle dafür.
- Bei 2G zuerst Route und Suche, dann Wetter und Blitzer, Bilder zuletzt.
- Letzte gute Daten mit Uhrzeit weiter zeigen, statt leer zu werden.
- Fertig, wenn: der Test mit gedrosseltem Netz eine Adresssuche schafft, während Wetter und Blitzer warten.

### 5. Code aufteilen (laufend, nur wo ohnehin geändert wird)
- `carscreen.cpp` (4900 Zeilen) und `controller.cpp` (4700 Zeilen) nach Seiten und Themen trennen, zuerst Radio und Musik.
- Kein großer Umbau auf einmal: Jeder Teil kommt erst, wenn Schritt 3 ihn prüft.

## Regeln bis dahin
- Bis Schritt 3 fertig ist: Fehler vor neuen Funktionen.
- Jeder Fehler aus einem Auto-Protokoll bekommt zuerst einen Test, der ihn zeigt, dann die Korrektur.
- Nach jedem Schritt eine Fahrt mit Protokoll, erst dann der nächste.

## Was nur das Auto zeigen kann
Verhalten der VW-Einheit, USB-Wackler, Ton über das Auto, echter Empfang. Das bleibt bei Testfahrten.
