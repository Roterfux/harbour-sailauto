# Netzmesser

Kleine Sailfish-OS-App, die Mobilfunk- und WLAN-Empfang in dBm misst und die Internetverbindung prüft. Eigenständig, SailAuto wird nicht gebraucht.

- Aktuelle Zelle: Signalstärke, Signalqualität (SNR, RSRQ), Band, dazu der Prozentwert, den Sailfish anzeigt
- Verlauf der letzten fünf Minuten und weitere Funkzellen in Reichweite
- Messung über eine Minute mit Namen, Mittelwert, Spanne, Zellwechseln und Netzausfällen; zum Vergleichen gespeichert
- WLAN-Signal und Band; während einer Messung alle 5 s ein Verbindungsaufbau (Antwortzeit, Ausfälle)
  über den gerade benutzten Weg, also WLAN oder Mobilfunk
- Download- und Upload-Tempo mit eigenen Knöpfen, begrenzt nach Zeit und Datenmenge
- Ausfall-Protokoll: ein Hintergrunddienst hält fest, wann das Netz verschwindet und was es zurückbringt
- Auf Wunsch startet der Dienst bei einem Ausfall den Mobilfunk neu (wie ein kurzer Flugmodus, WLAN bleibt an)
- Export als Text ohne Zellnummern, WLAN-Namen und Anbieter, weil Zellnummern und WLAN-Namen den Standort verraten

Beide Schalter sind anfangs aus; sonst ändert die App nichts am Netz. Ins Internet geht sie nur auf Knopfdruck. Messung: TCP-Verbindungsaufbau zu
`one.one.one.one:443` (Cloudflare), ohne Inhalt. Die Tempo-Knöpfe tauschen Testdaten mit `speed.cloudflare.com` aus,
höchstens 10 s und 30 MB Download oder 15 MB Upload (WLAN: 100 und 50 MB). Beim Upload zählt nur, was der Server bestätigt hat.

## Woher die Werte kommen

WLAN und Weg ins Internet: `net.connman.Manager.GetServices` (Stärke = dBm + 120, Sailfish-ConnMan).
Mobilfunk: `org.nemomobile.ofono.CellInfo` / `.Cell` (oFono fragt das Modem alle 5 s) und `org.ofono.NetworkRegistration`.
Die Prozentzahl von Sailfish ist der schlechteste von mehreren Messwerten (`binder_netreg.c` im
ofono-binder-plugin). Ein starkes, aber gestörtes Signal zeigt deshalb wenig Balken.

## Hintergrunddienst

`harbour-netzmesser-protokoll.service` (systemd, Benutzersitzung) startet `harbour-netzmesser --protokoll`. Er fragt nicht
ständig nach, sondern wartet auf D-Bus-Signale von oFono und ConnMan und weckt das Telefon nur während eines Ausfalls.
Das Protokoll liegt in `~/.local/share/org.roterfux/harbour-netzmesser/ausfaelle.json`. Zellnummern stehen nur als
Kürzel darin (SHA-256 mit einem Zufallswert, der auf dem Telefon bleibt).

Den Mobilfunk schaltet `org.ofono.Modem.SetProperty("Online")`. oFono erlaubt das nur der Gruppe `sailfish-radio`.
Diese Gruppe hat allein das Hilfsprogramm `/usr/libexec/harbour-netzmesser-modemneustart` (setgid). Es kann nur aus- und
wieder einschalten und lehnt ab, solange Netz da ist, ein Gespräch läuft oder der Flugmodus an ist.

## Test ohne Telefon

```bash
mkdir -p build && cd build && qmake ../harbour-netzmesser.pro CONFIG+=selftest && make && dbus-run-session ./netzmesser-selftest
```
