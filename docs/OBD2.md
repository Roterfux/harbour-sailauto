# OBD2 in SailAuto – Stand und Plan

## Stand (0.72.0, vorbereitet)

- Adapter: ELM327 (WLAN oder Bluetooth classic). Einstellung am Telefon unter **Dienste → OBD2-Adapter**.
  - WLAN: Adresse `192.168.0.10:35000` (Standard der meisten Adapter).
  - Bluetooth: Adresse `AA:BB:CC:DD:EE:FF`, optional `:Kanal`. Den Adapter vorher am Telefon koppeln.
    Die Verbindung läuft über einen RFCOMM-Socket direkt, QtBluetooth ist nicht nötig.
- Der Adapter verbindet sich nur, solange das Auto verbunden ist. Ohne Antwort gibt es alle 30 s einen neuen Versuch.
- Gelesen wird nur Standard-OBD2 (SAE J1979):
  - Modus 01: Live-Werte, nur die PIDs, die das Auto meldet.
  - Modus 03: gespeicherte Fehlercodes, alle 10 min.
- Es wird **nichts geschrieben und nichts gelöscht**: kein Modus 04, keine Codierung.
- Ausgabe:
  - Statistik-Seite am Telefon: Liste „OBD …“.
  - Protokoll: Adapter, Protokoll, Anzahl der Werte, Fehlercodes. Die FIN wird nicht gelesen.
- Test ohne Auto:

  ```bash
  python3 tools/elm327_sim.py --dtc P0420,U0100 --slow
  ```

  Dazu in der App den Modus WLAN mit der Adresse `127.0.0.1:35000` wählen.

## Was der Touran über Standard-OBD2 liefert

Typisch für VW ab etwa 2010 (CAN, Protokoll 6). Welche Werte tatsächlich kommen, steht nach der ersten Fahrt im Protokoll („Auto liefert N Messwerte“).

| PID | Wert | Nutzen in SailAuto |
|----|----|----|
| 0C | Drehzahl | Schaltanzeige, Spiel-Effekte, Eco-Trainer |
| 0D | Tempo | Ersatz, wenn ExLAP fehlt |
| 04 / 11 / 49 | Motorlast, Drosselklappe, Gaspedal | Fahrstil, Eco-Trainer |
| 10 | Luftmasse (MAF) | Verbrauch berechnen (Benziner: MAF/14,7/740 l) |
| 5E | Kraftstoff-Durchfluss | Verbrauch jetzt (bei VW selten) |
| 62 / 63 | Drehmoment % / Bezugs-Nm | Leistung in kW = Nm · U/min / 9549 |
| 05 | Kühlmittel | „Motor warm“-Hinweis: unter 60 °C sanft fahren |
| 5C | Öltemperatur | dasselbe, genauer (nicht jedes Steuergerät) |
| 0F / 46 | Ansaugluft / außen | Ersatz für die Außentemperatur |
| 0B / 33 | Saugrohrdruck / Luftdruck | Ladedruck = 0B − 33 (Turbo-Anzeige) |
| 2F | Tankfüllung | Ersatz, wenn ExLAP fehlt |
| 42 | Bordspannung | Batterie-Warnung (< 12,2 V im Stand, < 13,2 V bei laufendem Motor) |
| 1F | Motorlaufzeit | Fahrtdauer |
| 21 / 31 | km mit MKL / km seit Fehlerspeicher leer | Werkstatt-Info |
| A6 | Kilometerstand | nur neuere Steuergeräte |
| 01 | Motorkontrollleuchte + Anzahl Codes | Warnbanner |
| Modus 03 | Fehlercodes (P/C/B/U) | Liste mit Klartext |

## Nicht über Standard-OBD2 (nur VW-UDS, Modus 22, später)

Diese Werte brauchen die herstellerspezifischen Kennungen (DID) des Motor- oder Getriebesteuergeräts. Je nach Motor sind sie anders.

- **DSG-Öltemperatur** (Getriebe 0x7E1) – für den Touran mit DSG interessant.
- Ölstand, Ölwechsel-Fälligkeit (Service-Intervall).
- Diesel: Rußbeladung des DPF in g/%, letzte Regeneration, Regeneration läuft gerade, AdBlue-Reichweite.
- Ladedruck Soll/Ist, Injektor-Korrekturen.
- Batterie-Ladezustand (BMS, J367).

Plan dafür: Eine Tabelle pro Motorcode, freigeschaltet nach dem Motorcode. Zuerst nur lesen und protokollieren. Für den Test bitte eine Aufzeichnung aus dem Auto schicken.

## Nächste Schritte (Vorschlag)

1. **Auto-Info-Seite im Auto**: Kachel „Motor“ mit Kühlmittel, Öl, Spannung und Drehzahl, außerdem Fehlercodes mit Klartext. Dafür eine kleine Tabelle der häufigsten P-Codes.
2. **Warnbanner**:
   - Motorkontrollleuchte an
   - Spannung zu niedrig
   - Kühlmittel über 110 °C
   - „Motor kalt“ bei Vollgas unter 50 °C
3. **Verbrauch ohne ExLAP**: Verbrauch aus MAF und Tempo für Fahrtenbuch und Eco-Trainer.
4. **Turbo-/Leistungsanzeige** als Mini-Instrument (Ladedruck, kW) – nur im Stand oder beim Beifahrer-Modus.
5. **DSG-Temperatur über UDS** (siehe oben). Braucht eine Aufzeichnung.
6. **Diesel-DPF**: Hinweis „Regeneration läuft – nicht abstellen“.

## Hinweise

- Billige WLAN-Adapter spannen ein eigenes WLAN auf. Solange das Telefon darin hängt, geht das Internet nur über mobile Daten, wenn Sailfish das zulässt. Bluetooth ist meist bequemer.
- Manche Adapter leeren die Autobatterie im Stand. Am besten einen mit Schlafmodus nehmen oder abziehen.
- Ohne Zündung antwortet das Auto nicht. Die App versucht es dann alle 30 s weiter.
