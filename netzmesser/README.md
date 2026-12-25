# Netzmesser

Kleine Sailfish-OS-App, die Mobilfunk- und WLAN-Empfang in dBm misst und die Internetverbindung prüft. Eigenständig, SailAuto wird nicht gebraucht.

- Aktuelle Zelle: Signalstärke, Signalqualität (SNR, RSRQ), Band, dazu der Prozentwert, den Sailfish anzeigt
- Verlauf der letzten fünf Minuten und weitere Funkzellen in Reichweite
- Messung über eine Minute mit Namen, Mittelwert, Spanne, Zellwechseln und Netzausfällen; zum Vergleichen gespeichert
- WLAN-Signal und Band; während einer Messung alle 5 s ein Verbindungsaufbau (Antwortzeit, Ausfälle)
  über den gerade benutzten Weg, also WLAN oder Mobilfunk
- Export als Text ohne Zellnummern, WLAN-Namen und Anbieter, weil Zellnummern und WLAN-Namen den Standort verraten

Die App ändert keine Netzeinstellung. Ins Internet geht sie nur während einer Messung: TCP-Verbindungsaufbau zu
`one.one.one.one:443` (Cloudflare), ohne Inhalt.

## Woher die Werte kommen

WLAN und Weg ins Internet: `net.connman.Manager.GetServices` (Stärke = dBm + 120, Sailfish-ConnMan).
Mobilfunk: `org.nemomobile.ofono.CellInfo` / `.Cell` (oFono fragt das Modem alle 5 s) und `org.ofono.NetworkRegistration`.
Die Prozentzahl von Sailfish ist der schlechteste von mehreren Messwerten (`binder_netreg.c` im
ofono-binder-plugin). Ein starkes, aber gestörtes Signal zeigt deshalb wenig Balken.

## Test ohne Telefon

```bash
mkdir -p build && cd build && qmake ../harbour-netzmesser.pro CONFIG+=selftest && make && dbus-run-session ./netzmesser-selftest
```
