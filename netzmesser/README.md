# Netzmesser

Kleine Sailfish-OS-App, die den Mobilfunkempfang in dBm misst. Eigenständig, SailAuto wird nicht gebraucht.

- Aktuelle Zelle: Signalstärke, Signalqualität (SNR, RSRQ), Band, dazu der Prozentwert, den Sailfish anzeigt
- Verlauf der letzten fünf Minuten und weitere Funkzellen in Reichweite
- Messung über eine Minute mit Namen, Mittelwert, Spanne, Zellwechseln und Netzausfällen; zum Vergleichen gespeichert
- Export als Text ohne Zellnummern und ohne Anbieter, weil Zellnummern den Standort verraten

Die App liest nur (oFono über D-Bus) und ändert keine Netzeinstellung.

## Woher die Werte kommen

`org.nemomobile.ofono.CellInfo` / `.Cell` (oFono fragt das Modem alle 5 s) und `org.ofono.NetworkRegistration`.
Die Prozentzahl von Sailfish ist der schlechteste von mehreren Messwerten (`binder_netreg.c` im
ofono-binder-plugin). Ein starkes, aber gestörtes Signal zeigt deshalb wenig Balken.

## Test ohne Telefon

```bash
mkdir -p build && cd build && qmake ../harbour-netzmesser.pro CONFIG+=selftest && make && dbus-run-session ./netzmesser-selftest
```
