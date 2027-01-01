# SailAuto (harbour-sailauto)

Sailfish-OS-App, die sich gegenüber einer Android-Auto-Head-Unit wie ein
Android-Telefon verhält: Sie spricht das Android-Auto-Protokoll (AAP),
schickt eine eigene Auto-Oberfläche als H.264-Video und nimmt Touch-Eingaben
zurück. Läuft per USB in einem echten Auto (VW Touran, MIB2) und gegen **OpenAuto**
(Raspberry Pi / Linux-PC).

> Kein Google-Produkt. Kein Android-Code. Eigene Implementierung des
> Protokolls, Werte gegen aasdk (die Bibliothek unter OpenAuto) geprüft.

## Was die erste Version konnte

| Bereich | Stand |
|---|---|
| Transport | TCP, Telefon lauscht auf Port 5277 (OpenAuto „Wireless“/„Connect to device“) |
| Version + TLS | Telefon = TLS-Server (TLS 1.2), eigenes Zertifikat oder selbstsigniertes Dev-Zertifikat |
| Service Discovery | liest Video-Auflösung, Ränder, DPI, Touch-Größe der Head Unit |
| Video | QPainter-Oberfläche → H.264. Versucht GStreamer (droidvenc, x264, openh264), sonst eingebauter Encoder: geänderte 16×16-Blöcke unkomprimiert (I_PCM), unveränderte als Skip – verlustfrei, ohne Abhängigkeiten. Flusskontrolle über ACKs |
| Touch | Tippen/Ziehen der Head Unit landet in der Auto-Oberfläche |
| Sensoren | Nachtmodus (dunkles Theme), Fahrstatus |
| Keepalive | Antwortet auf Pings (OpenAuto trennt sonst nach ~10 s) |
| Sailfish-UI | Silica-Seite: Start/Stop, IP-Adresse, Status, Protokoll, Cover |

Seither dazugekommen: USB, Ton, Tasten/Drehregler, Navigation, Musik, Telefon und
vieles mehr (siehe unten). Noch **nicht** drin: Mikrofon über Android Auto,
kabelloses Android Auto mit echtem Auto.

## Aufbau

```
src/aap/protobuf.h     Mini-Protobuf (kein protoc nötig)
src/aap/protocol.h     Kanal- und Nachrichten-IDs (aus aasdk_proto geprüft)
src/aap/cryptor.*      OpenSSL über Memory-BIOs (TLS läuft in AAP-Nachrichten)
src/aap/session.*      Zustandsmaschine Telefon-Seite, Framing, Verschlüsselung
src/video/carscreen.*  Auto-Oberfläche (800x480 / 720p / 1080p, Sicherheitsrand)
src/video/h264encoder.* GStreamer appsrc → Encoder → h264parse → appsink, Fallback-Kette
src/video/pcmh264.*    eingebauter H.264-Encoder (I_PCM + P_Skip), immer verfügbar
src/controller.*       TCP-Server, verbindet alles, QML-Schnittstelle
qml/                   Silica-Oberfläche auf dem Telefon
tools/hu_sim.py        Head-Unit-Simulator (verhält sich wie OpenAuto)
```

Ablauf einer Sitzung:

```
HU  VERSION_REQUEST ───────────────▶ Telefon   VERSION_RESPONSE ◀──
HU  SSL_HANDSHAKE  ◀──────────────▶ Telefon   (HU = TLS-Client)
HU  AUTH_COMPLETE  ───────────────▶
    SERVICE_DISCOVERY_REQUEST ◀──── Telefon   ──▶ RESPONSE (Kanäle)
    CHANNEL_OPEN (Video, Input, Sensor) ◀── Telefon
    Video: SETUP → START → VIDEO_FOCUS → H.264-Frames, HU ACKt jeden Frame
    Input: BINDING → Touch-Events von der HU
    PING alle 5 s von der HU → PING_RESPONSE
```

## Testen ohne Telefon (Linux)

```bash
sudo apt install qtbase5-dev qt5-qmake libssl-dev libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-plugins-ugly ffmpeg
```

```bash
mkdir build && cd build && qmake CONFIG+=desktop ../harbour-sailauto.pro && make -j
```

```bash
QT_QPA_PLATFORM=offscreen ./harbour-sailauto
```

In einem zweiten Terminal (tippt nach 2 s auf „Musik“):

```bash
python3 tools/hu_sim.py --seconds 8 --out out.h264 --tap 300,250@2
```

```bash
ffmpeg -i out.h264 -vf "select=eq(n\,120)" -frames:v 1 shot.png
```

Ergebnis hier im Container: TLS 1.2, 3 Kanäle offen, ~31 fps, Pings
beantwortet, Touch wechselt die Seite, Nachtmodus schaltet das Theme.

## OpenAuto unter Windows (WSL2) – getestet

Das Original `f1xpl/openauto` baut mit aktuellem Boost nicht mehr. Der
gepflegte Fork `opencardev` (Crankshaft NG) baut auf Ubuntu 24.04 und
funktioniert mit SailAuto (getestet: aasdk `9bf6adf`, openauto `4cc739b`,
Video 800x480@60 und Touch).

Windows 10/11, PowerShell als Admin:

```powershell
wsl --install -d Ubuntu-24.04
```

Danach im Ubuntu-Fenster:

```bash
sudo apt update && sudo apt install -y git build-essential cmake pkg-config libboost-all-dev libusb-1.0-0-dev libssl-dev libprotobuf-dev protobuf-compiler libabsl-dev qtbase5-dev qt5-qmake qtmultimedia5-dev libqt5multimedia5-plugins libqt5multimediawidgets5 qtconnectivity5-dev librtaudio-dev libpulse-dev libtag1-dev libblkid-dev libgps-dev libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-plugins-ugly gstreamer1.0-libav
```

```bash
git clone https://github.com/opencardev/aasdk && cd aasdk && mkdir build && cd build && cmake -DCMAKE_BUILD_TYPE=Release .. && make -j$(nproc) && sudo make install && sudo ldconfig && cd ~
```

```bash
git clone https://github.com/opencardev/openauto && cd openauto && mkdir build && cd build && cmake -DCMAKE_BUILD_TYPE=Release -DNOPI=ON .. && make -j$(nproc) && cd ~
```

**Wichtig unter WSL:** OpenAuto verbindet sich beim Start mit einem GPS-Dienst
auf `127.0.0.1:2947`. Unter WSL (mirrored) hängt das ewig, OpenAuto sendet dann
nie etwas. Abhilfe: in einem eigenen Fenster einen Dummy offen lassen:

```bash
nc -lk 127.0.0.1 2947
```

Audio von OpenAuto abschalten (SailAuto hat noch keinen Ton), im Startordner:

```bash
cd ~ && printf '[AudioChannel]\nMediaEnabled=false\nGuidanceEnabled=false\nSystemEnabled=false\nTelephonyEnabled=false\n\n[Audio]\nOutputBackendType=1\n' > ~/openauto.ini
```

Starten (der Fork zeigt den WLAN-Knopf nur, wenn diese Datei existiert;
`gateway_wlan0` trägt die IP vor und verbindet sofort):

```bash
touch /tmp/mobile_hotspot_detected && echo 192.168.1.23 > /tmp/gateway_wlan0
```

```bash
~/openauto/build/bin/autoapp-*
```

Sicherheitshinweis „OK“ → Kachel oben links („WiFi“) → verbindet zu Port 5277.
Ohne Telefon zuerst gegen den Linux-Build von SailAuto in derselben WSL
testen: IP `127.0.0.1`.

## Testen mit OpenAuto

1. OpenAuto auf Raspberry Pi, Linux-PC oder Windows/WSL2 (siehe oben)
   bauen. Crankshaft-NG-Images enthalten es fertig.
2. Telefon und OpenAuto ins selbe WLAN (oder Pi in den Hotspot des Telefons).
3. Auf dem Telefon SailAuto öffnen, Schalter „Auf Head Unit warten“ an.
4. In OpenAuto „Wireless“ / „Connect to device“ → IP aus der App eingeben.
5. Im SailAuto-Protokoll sieht man jeden Schritt; Fehler bitte von dort kopieren.

## USB (Auto per Kabel) – experimentell

Ab 0.1.5. Wie ein Android-Telefon meldet sich das Telefon am USB-Host (Auto
oder OpenAuto am PC) als „Android Open Accessory“ (18d1:2d00); danach läuft
dasselbe Protokoll wie über WLAN, nur über `/dev/usb_accessory`.
Voraussetzung: Kernel mit `CONFIG_USB_CONFIGFS_F_ACC` (Xperia 10 III: ja).

Auf dem Telefon (root):

```bash
devel-su sh /usr/share/harbour-sailauto/aoa-gadget.sh on
```

Dann in SailAuto „USB (Auto per Kabel)“ einschalten und Kabel einstecken.
Zurück zu normalem USB (MTP/Entwicklermodus):

```bash
devel-su sh /usr/share/harbour-sailauto/aoa-gadget.sh off
```

Notfalls: Kabel ab/an oder Neustart. Die App läuft dafür ohne Sailjail-Sandbox.

Ab 0.4.2: Sendet das Auto 15 s nach dem Öffnen nichts (z. B. nach einer
abgebrochenen Sitzung), meldet die App das USB-Gerät kurz ab und wieder an –
wie Kabel neu einstecken (höchstens 3× hintereinander). Von Hand: Pull-down
„USB neu verbinden“.

Probe am PC vor dem Auto: OpenAuto im USB-Modus. Unter WSL das Telefon mit
[usbipd-win](https://github.com/dorssel/usbipd-win) durchreichen
(`usbipd attach --wsl --auto-attach --busid <id>`) und `autoapp` mit
`sudo -E` starten (libusb braucht Rechte).

## Statusleiste, Apps, Benachrichtigungen

Ab 0.6.0.

**Bedienung im Auto (ab 0.28.0)**: Leiste links (Fahrerseite) statt Titelleiste
oben: Uhr und Status, darunter Start, Karte, Musik, Telefon, Apps. Die Seiten
nutzen die ganze Höhe, alles hält 16 px Abstand zum Rand. Unten in der Leiste
ein kleines Feld mit dem, was die Seite nicht zeigt: nächste Abbiegung (Antippen
= Karte), sonst die laufende Musik (Antippen = Pause/Weiter, halten = Musik),
sonst das Wetter. Uhr/Status antippen = Info. In Listen, Tastatur, Kontakt:
„‹ Zurück“ oben links; die eigene Seite in der Leiste nochmal antippen führt
ganz zurück.

**Start (ab 0.29.0)**: links die Karte (mit nächster Abbiegung), rechts Karten
für Musik (Cover, Titel, Zurück/Pause/Weiter), Ziel (Ankunft, Strecke, Stau;
ohne Route: Zuhause/Arbeit) und Wetter. Antippen der Karte = Seite „Karte“.
Ohne Karte (abgeschaltet): die drei großen Kacheln wie bisher.

**0.99.4 – Sauberes Ende**

- **Kein Absturz und kein Hängen beim Beenden mehr:** Beendet das System die App (z. B. beim Update oder Herunterfahren), konnte sie selten dabei abstürzen oder hängen bleiben. Dann blieben USB und Ton umgeschaltet.

**0.99.3 – Autostart braucht weniger Akku**

- **Autostart-Wächter schläft wirklich:** Bei ausgeschaltetem Bildschirm weckte ihn jeder Schlafversuch des Telefons mit Hunderten Meldungen, die ihn nichts angehen. Jetzt bekommt er nur noch die Meldungen des Android-Auto-Anschlusses. Das Auto wird wie bisher über USB und Bluetooth erkannt.

**0.99.2 – Klänge ohne Knarzen**

- **Aussetzer behoben:** Das Auto nimmt auf dem Ansage-Kanal nur vier Pakete auf einmal an. Bisher waren das zusammen 80 ms Ton, jede kleine Verzögerung riss ein Loch. Jetzt sind die Pakete größer, der Vorrat ist gut dreimal so lang. Das hilft allen Fahrzeug-Klängen und den Warntönen.
- **Festliche Klänge neu gestimmt:** weiche Anschläge, runde Töne, kein Rauschknistern mehr. Bei allen Fahrzeugen schalten Obertöne in gleitenden Tönen nicht mehr ruckartig ein und aus.

**0.99.1 – Schnee auch am Tag**

- **Winterkarte am Tag:** Vom 1. Dezember bis 6. Jänner liegt das Land in sanftem Schneeblau statt Beige, Wälder sind bereift, 3D-Häuser haben weiße Dächer. Darauf sind die Flocken gut zu sehen, und die weißen und gelben Straßen heben sich deutlicher ab als vorher.
- Die Flocken sind am Tag größer, ganz weiß und haben einen feinen Schatten. Straßennamen liegen weiter darüber.
- In der Nacht bleibt alles wie es war. Schalter wie bisher: „Feiertags-Look“.
- **Stehendes Bild löst sich selbst:** Kommt drei Sekunden lang kein Bild ins Auto, zum Beispiel weil eine Bestätigung verloren ging, macht SailAuto von selbst weiter und schreibt den Grund ins Protokoll. Vorher blieb das Bild bis zum Neuverbinden stehen.

**0.99.0 – Festliche Fahrzeuge**

- Rund um die Feste fährt auf der Karte von selbst ein passendes Fahrzeug:
  - 1. Dezember bis 6. Jänner: **Rentierschlitten** mit Weihnachtsmann, die Rentiere galoppieren
  - 24. bis 26. Dezember: das **Christkind** fliegt mit schlagenden Flügeln
  - 31. Dezember und 1. Jänner: eine **Rakete**, die Funken sprüht
  - Palmsonntag bis Ostermontag: der **Osterhase** hoppelt mit einem Korb voller Eier
  - Fasching (Donnerstag bis Dienstag): ein **Faschingswagen**, aus dem Konfetti fliegt
- Danach ist das eigene Fahrzeug wieder da. Wer während eines Festes selbst ein Fahrzeug wählt, behält es bis zum nächsten Fest.
- Alle fünf stehen auch das ganze Jahr im Menü, jedes mit eigenem Klang.

**0.98.0 – Schnellere Karte, mehr Feiertage**

- **Karte schneller:** Bisher wurde in jedem Bild die ganze Route gezeichnet, auch der Teil weit außerhalb des Bildschirms, und jeder Buchstabe der Straßennamen neu geformt. Im Test mit 60 km Route und dichter Stadt sinkt die Zeit je Bild von 66 auf 7 ms.
- **Karte bis zum oberen Rand:** Der Himmelstreifen und der Dunst sind weg. Das Kartenbild liegt jetzt vor dem Auto statt rund um es und wird seltener neu gebaut.
- **Feiertage:** Fasching mit Konfetti, Ostern mit Eiern und Hasen, Valentinstag, Muttertag, Vatertag, Nationalfeiertag, Halloween, Weihnachten und viele „Tag des …“ (Baumes, Hundes, Kaffees, der Musik, der Raumfahrt …). Passende Symbole ziehen über die Karte, einmal am Tag kommt ein Gruß. An den großen Festen leuchten die markierten Häuser in passenden Farben. Schalter wie bisher: „Feiertags-Look“.
- Im Protokoll steht am Ende jeder Verbindung, wie lange die Karte zum Zeichnen braucht.

**0.97.0 – Arbeit, Favoriten und Feiertage auf der Karte**

- **Arbeit** ist auf der Karte blau markiert (Koffer), **Favoriten** violett (Stern). Zuhause bleibt golden, das Ziel rosa. Jede Adresse wird einmal gesucht und dann gemerkt.
- **Feiertags-Look:** Vom 1. Dezember bis 6. Jänner schneit es leicht über die Karte, die markierten Häuser haben Schnee und bunte Lichter am Dach. Am 31. Dezember und 1. Jänner gibt es Feuerwerk über dem Ziel und bei der Ankunft. Abschalten: Einstellungen im Auto, „Feiertags-Look“.
- Behoben: Die Stelle von „Zuhause“ wurde beim Wählen eines Zwischenstopps gemerkt statt beim Wählen des Ziels.

**0.96.0 – Das Fahrzeug fährt mit**

- **Bremsen:** Beim Verzögern leuchten Bremslichter auf und werfen einen roten Schein auf die Straße, die Nase taucht ein. Grundlage ist das Tempo der letzten Sekunde, leichtes Ausrollen zählt nicht.
- **Beschleunigen:** Die Nase hebt sich, Flammen und Antriebe werden länger.
- **Kurven:** Autos neigen sich leicht nach außen und schlagen die Vorderräder ein, Raumschiffe legen sich in die Kurve.
- **Blinker:** Vor jedem Abbiegen auf der Route blinkt das Fahrzeug auf der richtigen Seite, etwa 5 Sekunden vorher. Das kommt aus der eigenen Navigation, nicht vom echten Blinkerhebel.
- Der Pfeil bleibt ein einfacher Pfeil.

**0.95.1 – Klang beim Auswählen**

- Wer im Auto ein Fahrzeug auswählt, hört gleich kurz seinen Klang (höchstens zwei Sekunden).
- Der Schalter in den Einstellungen heißt jetzt „Fahrzeug-Klang“ und gilt für die Auswahl und die Ankunft.
- Warntöne (Blitzer, Tempo) haben Vorrang vor dem Fahrzeug-Klang.

**0.95.0 – Klang am Ziel, Lichter schimmern**

- Am Ziel spielt SailAuto einen kurzen Klang, der zum gewählten Fahrzeug passt: zweimal Hupen bei „Mein Auto“, Blitze bei der Zeitmaschine, eine Sirene beim Geisterkombi, eine Fanfare beim Go-Kart, Zirpen beim Sternenjäger und so weiter. Alle Klänge sind selbst erzeugt. Das Auto senkt die Musik dafür kurz ab. Während eines Anrufs bleibt es still. Abschalten: Einstellungen im Auto, „Klang am Ziel“.
- Wer am Ziel vorbeirollt, um zu parken, bekommt keine neue Route mehr.
- Die Lichter der Fahrzeuge werfen einen leichten Schimmer auf die Karte: rot hinter den Rücklichtern, ein Lichtkegel vor den Scheinwerfern, farbig unter Antrieben und Lampen der Raumschiffe. Nachts ist er deutlich, am Tag nur angedeutet.
- Das Go-Kart hat jetzt Scheinwerfer und Rücklichter.

**0.94.0 – Eigenes Fahrzeug wählen, Ziel und Zuhause farbig**

- Auf der Karte das kleine Auto antippen: Ein Menü mit zwölf Fahrzeugen öffnet sich, jedes dreht sich auf seiner Kachel. Seite 1 zeigt Autos (Zeitmaschine, Nachtflitzer, Sprechendes Auto, Geisterkombi, Go-Kart), Seite 2 Raumschiffe und den Pfeil. Antippen wählt aus, die Wahl bleibt gespeichert. Raumschiffe schweben über der Straße. Die Auswahl gibt es auch am Telefon unter „Ziele“.
- Das Haus am Ziel leuchtet pink, mit Zielflagge auf dem Dach und Ringen am Boden. Gibt es dort kein Haus, wird der Platz markiert.
- Zuhause ist immer markiert, auch ohne Route: ein goldenes Haus mit rotem Dach, Haus-Zeichen und kleinen Herzen. Die Lage sucht SailAuto einmal zur Adresse unter „Ziele“ und merkt sie sich.
- Beides ist auch zu sehen, wenn Gebäude und Details ausgeblendet sind.
- Im Stand bewegen sich die Marken nicht, das spart Strom.
- Innen: Wetter, Telefon, Video, Nachrichten, Navigation und USB liegen jetzt in eigenen Dateien (Schritt 5).

**0.93.1 – Aufgeräumt**:
- Radio und Musik liegen im Code jetzt in eigenen Dateien. Im Auto ändert sich nichts, alle Seiten sehen genau gleich aus.

**0.93.0 – Besser bei schwachem Empfang**:
- Route, Adresssuche, Spritpreise und Rastplätze haben Vorrang. Wetter, Blitzer, Verkehr und Kartenbilder warten so lange und kommen danach.
- Bei 2G lädt die Karte höchstens zwei Bilder zugleich. Eine Suche hält laufende Kartenbilder an.
- Eine langsame Antwort wird nicht mehr abgebrochen, solange noch Daten kommen.
- Beim Start ohne Netz steht das letzte Wetter aus der Gegend da, höchstens drei Stunden alt und mit Uhrzeit.
- Behoben: Unwetterwarnungen verschwanden beim ersten Netzfehler. Ohne Netz wurde die Route bei jeder neuen Position sofort wieder angefragt, jetzt alle 10 Sekunden.

**0.92.0 – Alle Seiten im selben Stil**:
- Karten, Zeilen und Tasten haben überall dieselben Ecken. Reiter und „Zurück“ sind überall gleich hoch, rund und gleich beschriftet.
- Die Tasten zum Blättern sind immer links beim Fahrer und gleich breit. Bei Nachrichten, Suchergebnissen, Adressen, Video und Einstellungen waren sie rechts.
- Titel und zweite Zeilen haben überall dieselbe Größe, die App-Namen auf einer Seite auch. Leere Seiten sehen gleich aus.
- Behoben: „Stumm“ beim Anruf war bei Tag kaum lesbar, „Antippen startet die App“ war unsichtbar, dunkle Ränder an Reitern und Schaltern.

**0.91.0 – Einheitliche Anzeigen auf der Karte**:
- Alle Anzeigen auf der Karte haben jetzt dieselbe Durchsichtigkeit, dieselben Ecken, keine Rahmen und die Farben des gewählten Themes. Bisher waren Glocke und Stauwarnung ganz deckend, und das Tempofeld hatte eigene Farben.
- Nur noch zwei Höhen: Abbiegen, Ankunft, Player und Tempo sind gleich hoch, ebenso Spuren, Stauwarnung und die runden Tasten. Die Abstände sind überall gleich.
- Zweite Zeilen sind überall gleich groß. Bei Stau steht in der Ankunft „14:32 · +7 min Stau“ statt einer verkleinerten Zeile.
- „Abseits der Route“ hat einen Hintergrund, „GPS schwach“ verdeckt den Verbrauch nicht mehr.
- Behoben: Die Glocke lag auf der Pause-Taste des kleinen Players.

**0.90.2 – Automatische Testfahrten vor jedem RPM** (Schritt 3 aus [docs/STABILITAET.md](docs/STABILITAET.md)):
- Vor jedem RPM fährt die ganze App sieben Testfahrten gegen den Auto-Simulator, einmal normal und einmal mit Speicherprüfung: alle Seiten, Netz weg, Server hängt, Apps stumm, OBD-Adapter stumm, wildes Tippen, Kabel gezogen. Schlägt eine fehl, gibt es kein RPM.
- Nachts kommt ein Dauerlauf von 2 Stunden dazu, der auf wachsenden Speicher achtet.
- An der App selbst ändert sich nichts Sichtbares.
- Selbst ausführen: `tests/fahrt.py --app build/harbour-sailauto --selftest build/sailauto-selftest`

**0.90.1 – USB-Abbrüche: schneller wieder da, Ursache im Protokoll**:
- **Schneller verbunden**: Schweigt das Auto nach einem Abbruch, meldet sich das Telefon nach 6 s neu an, vorher nach 12 s.
- **Ursache**: Bei jedem Abbruch steht im Protokoll, ob das Auto noch Strom liefert. „Strom weg“ heißt: Kabel oder Buchse ohne Kontakt, oder das Auto hat die Buchse abgeschaltet. „Strom noch da“ heißt: nur die Daten sind weg.
  - Dazu, ob der Root-Dienst USB kurz davor neu angemeldet hat, und wie lange die Verbindung weg war.
- **Bilanz**: Abbrüche während der Fahrt und Versuche ohne Antwort vom Auto werden getrennt gezählt. Bisher galt beides als „USB getrennt“.

**0.90.0 – Video: Ladeanzeige, kleinere Auflösung bei schwachem Netz**:
- **Ladeanzeige**: Ein Punktekreis zeigt, dass etwas passiert, darunter steht was: „Suche Video … 7 s“, „Lädt Video …“, „Puffert …“ mit Prozent. Auch die Videoliste zeigt ihn beim Laden.
- **Kleinere Auflösung**: Wartet das Video zusammen mehr als 12 s oder stockt es dreimal in einer Minute, holt SailAuto dasselbe Video in 360p, danach 240p und 144p, und macht an derselben Stelle weiter. Bricht ein Stream ab, geht es genauso weiter statt zu enden.
  - Die kleinere Auflösung gilt 10 Minuten auch für die nächsten Videos, danach wird wieder die volle versucht.
- Videos aus einer einzigen Adresse puffern jetzt ebenfalls: Bei schwachem Netz blieb das Bild bisher ohne Hinweis stehen.
- Der Selbsttest hat zwei Punkte mehr (Start mittendrin, kleinere Auflösung).

**0.89.0 – Video: scharf, bildfüllend, im Takt; Sender schneller**:
- **Bild und Ton laufen nicht mehr auseinander**: Kam das Telefon mit dem Umrechnen nicht nach, wurde trotzdem jedes Bild gezeigt, und das Bild hinkte immer weiter hinterher (im Test 1,2 s nach 3 s Video). Jetzt lässt SailAuto zu späte Bilder aus (im Test unter 0,1 s).
  - Das Rechnen selbst ist leichter: erst verkleinern, dann Farben umrechnen, auf zwei Kernen.
  - „Bild +… ms“ wirkt jetzt auch bei Videos, deren Bild und Ton aus einer Adresse kommen.
  - Das Protokoll nennt am Ende Bildzahl, Größe und größten Versatz.
- **Schärfer**: Das Bild kommt in der Größe des Auto-Displays an, vorher auf 640x360 verkleinert. YouTube wird bis 480p geladen, bei schärferen Displays bis zu deren Zeilenzahl.
- **Bildfüllend**: Das Video füllt den Schirm ohne schwarze Balken, die Ränder werden abgeschnitten. „Füllen“ oben im Player schaltet auf „Ganz“ um (ganzes Bild mit Balken).
- **Vollbild von Anfang an**: Nähert sich eine Hand dem Display (Sensor im Auto), kommen Seitenleiste und Knöpfe. 3 s nachdem sie weg ist, ist das Vollbild wieder da. Autos ohne Sensor: antippen zeigt die Knöpfe.
- **Pause bei Anruf und Verkehrsfunk**, danach läuft das Video von selbst weiter. ▶ spielt sofort weiter.
- **Losfahren**: Das Video samt Ton pausiert jetzt auch nach dem Tempo (ab 6 km/h), falls das Auto Fahrstatus oder Gang spät meldet.
- **Autoradio**: Ein Tipp auf einen Sender schaltet nach etwa 1 s um, vorher bis zu 14 s.
  - Der Touran sagt zu zwei von vier Arten der Senderwahl „angenommen“, bleibt aber stehen. Jetzt kommt die passende zuerst, und SailAuto merkt sie sich über den Neustart hinaus. Klappt sie nicht, folgt die nächste nach 3 s statt 6 s.

**0.88.1 – YouTube: Bild bricht nicht mehr beim Start ab**:
- Videos mit getrenntem Bild und Ton (der normale Weg über yt-dlp) endeten sofort mit „Internal data stream error“.
  - Ursache: Der Video-Chip des Telefons gab seine Bilder im Grafikspeicher aus, den SailAuto nicht lesen kann. Jetzt verlangt SailAuto lesbare Bilder.
- Bricht ein Video ab, steht im Protokoll jetzt der genaue Grund (ohne Adressen).
- Der Test vor jedem Build spielt ein Video auf beiden Wegen ab, mit einem Nachbau dieses Decoders.

**0.88.0 – Andere Apps halten SailAuto nicht mehr an** (Schritt 2 aus `docs/STABILITAET.md`):
- Musik-Player, Anrufe, Pure Maps, Telefonstatus, SMS und OBD über Bluetooth werden im Hintergrund gefragt. Friert eine App ein, laufen Bild, Touch und die Verbindung zum Auto weiter. Vorher stand SailAuto dann bis zu 2 s.
- Antwortet ein Player nicht, zeigt SailAuto weiter das letzte Lied und fragt nach 10 s wieder.
- „Listen von …“ auf der Musikseite erscheint, sobald der Player geantwortet hat. Die Seite selbst ist sofort da.
- Der Test vor dem Build hat jetzt 53 Punkte, mit eingefrorenen Apps als Gegenstelle.

**0.87.0 – Hänger und Abstürze stehen im Protokoll** (Schritt 1 aus `docs/STABILITAET.md`):
- **Hänger**: Steht SailAuto im Auto länger als eine halbe Sekunde, kommt „Hänger: 1200 ms bei: Musik: Player abfragen“ ins Protokoll. Ist die Aufgabe unbekannt, steht die Aufrufkette dabei.
- **Absturz**: Der nächste Start meldet „Letzter Lauf nicht sauber beendet“ mit Signal und Aufrufkette. Auch wenn das System die App beendet hat oder der Akku leer war.
- **Bilanz** am Ende jeder Fahrt: Hänger, Speicher, gescheiterte Anfragen je Dienst, Gründe für Verbindungsenden.
- Neben dem RPM liegt eine Datei `.debug.xz`. Sie macht Absturz-Adressen lesbar und gehört nicht aufs Handy.

**0.86.1 – Ersatz-Server für Blitzer, Rastplätze, Ortsschilder**:
- **Ersatz-Server**: overpass-api.de besteht aus zwei Rechnern, und oft ist nur einer überlastet. Kommt ein Fehler oder 20 s nichts, fragt SailAuto beide einzeln (z. und lz4.overpass-api.de). Wer geholfen hat, wird eine halbe Stunde lang zuerst gefragt. Mit eigener Adresse wird nur diese gefragt.
  - Antwortet keiner, werden die Pausen länger: 1, 2, 4, 8, 16 Minuten.
  - Der Ersatz aus 0.86.0 (overpass.private.coffee) ist wieder draußen: Seine Datenbank fehlt zurzeit.
- **Überlastet heißt nicht leer**: Ein überlasteter Server meldet „0 Treffer“ mit einem Hinweis. SailAuto hielt das bisher für „keine Blitzer hier“.
- **Selbsttest** in der App: fragt den Ersatz mit und zeigt es an. Der Test vor dem Build hat jetzt 27 Punkte.

**0.85.0 – Selbsttest in der App**:
- **Selbsttest**: Seite Dienste, Knopf „Selbsttest aller Dienste“ (auch im Pulldown-Menü). Jeder eingeschaltete Dienst wird wirklich gefragt, und die Antwort muss so aussehen, wie SailAuto sie lesen kann. „Antwortet irgendwas“ reicht nicht mehr.
  - Unter jedem Dienst steht ✓ oder ✗ mit dem Grund, oben die Summe. Beides steht auch im Protokoll.
  - Ausgeschaltete Dienste und TomTom ohne Schlüssel zählen als „nicht geprüft“.
  - Bei „Nur Telefon“ und eigener Adresse wird nur geprüft, ob der Server antwortet.

**0.84.0 – Selbsttest der Dienste, verlorene Anfragen**:
- **Selbsttest**: Vor jedem RPM-Build fragt jede Dienst-Klasse einen nachgebauten Server, und das Ergebnis wird geprüft (19 Punkte, `tests/selftest.cpp`). Schlägt einer fehl, gibt es kein RPM. Zusätzlich meldet der Build, welche echten Server gerade nicht antworten (nur Hinweis).
- **Netz**: Scheiterte eine Anfrage oder wechselte das Netz, wurden gleichzeitig laufende Anfragen still mit abgebrochen (z. B. Unwetterwarnungen und Ortsname neben dem Wetter). Gefunden durch den Selbsttest, behoben.
- **OBD**: Der übersprungene, stumme Adapter löst nach 60 s keine neuen Versuche mehr aus.

**0.83.0 – Herz im Radio, Liednamen aus der Online-Playlist, Theme**:
- **Herz**: Auf der Radioseite neben dem Liedtitel. SailAuto bittet TuneBridge, das Lied zu den Favoriten zu legen, und startet TuneBridge dafür, wenn es nicht läuft. „In TuneBridge gespeichert“ kommt erst, wenn das Lied dort wirklich in den Favoriten steht.
  - **TuneBridge braucht dafür ein Update** (`tunebridge:favorite`, `docs/tunebridge-carlink.md`). Bis dahin merkt sich SailAuto das Lied und fragt beim nächsten Herz wieder.
- **Liednamen**: Zuerst gilt der Titel aus dem Internetstream des Senders (Online-Playlist), der Radiotext nur, solange dort nichts kommt. Passt der Stream nur ähnlich zum Sendernamen, gewinnt der Radiotext. Der Stream wird jetzt bei laufendem Radio alle 30 s gefragt (Dienst „Liedtitel fürs Autoradio“ schaltet das ab).
- **Theme**: VW Blau, Sailfish und Retro gelten auch im Radio. Die Farbe vom Senderlogo gibt es nur noch beim Look „Standard“.

**0.82.0 – Adresssuche**:
- **Adresssuche**: Die Anfrage an die Offline-Suche am Telefon (OSM Scout Server) hatte keine Zeitgrenze. Nahm der Server die Verbindung an und antwortete nie, kam nichts zurück, und im Protokoll stand auch nichts.
  - Jetzt gilt eine Grenze von 20 s, danach sucht SailAuto online (Photon).
  - Eine neue Suche verwirft die verspätete Antwort der alten.
  - Im Protokoll steht, wo gesucht wird und warum gewechselt wurde. Der Suchbegriff steht nicht darin. Scheitert auch die Online-Suche, folgt eine „Netz-Diagnose“.

**0.81.0 – Protokoll vom 22.12. 07:36: Netz-Diagnose, stummer OBD-Adapter**:
- **Wetter und Blitzer**: Unterwegs kam trotz 4G oft keine Antwort („abgebrochen“). Die Ursache ist noch unbekannt.
  - Scheitert das Wetter, steht jetzt eine „Netz-Diagnose“ im Protokoll: online oder offline, Art des Zugangs, wie lange die Namensauflösung und die TCP-Verbindung zum Wetterserver dauern. Höchstens alle 4 Minuten. Namen von Netzen stehen nicht darin.
  - „HTTP 502“ bei den Blitzern kommt vom Server.
- **OBD**: Hat ein Adapter in drei Runden kein einziges Byte geschickt, wird er nicht bei jeder Fahrt neu versucht. Er wird übersprungen, bis SailAuto neu startet. Ein Adapter mit anderem Namen wird sofort versucht.

**0.80.0 – Looks für die Anzeige im Auto**:
- **Looks**: Unter Ziele & Anzeige gibt es „Look“, auch in den Einstellungen im Auto. Jeder Look hat eine helle und eine dunkle Variante. Wann hell oder dunkel gilt, bleibt wie bisher („Aussehen“).
  - **Standard**: die bisherigen Farben.
  - **VW Blau**: hell grau mit VW-Blau, nachts schwarz mit Eisblau.
  - **Sailfish**: wie Standard, hell und dunkel leicht in der Farbe deiner Ambience getönt.
  - **Retro**: beige mit Orange, nachts braun mit Bernstein.
- **Ambience**: Die Akzentfarbe folgt der Ambience des Telefons (Standard und Sailfish), alle 30 s gelesen. Schalter „Farbe der Ambience“ zum Ausschalten. Im Protokoll steht „Look: Ambience-Farbe des Telefons #…“. Ist sie nicht lesbar, gilt die Standardfarbe.
- **Senderlogo**: Auf der Autoradio-Seite und in der Senderliste färbt die Hauptfarbe des Senderlogos den Akzent (graue Logos ändern nichts).
- **Lesbarkeit**: Jede Akzentfarbe wird bei Bedarf aufgehellt oder abgedunkelt (Kontrast mindestens 3:1). `tools/theme_contrast.cpp` prüft alle Looks, hell und dunkel, mit fünf Ambience-Farben: Text 4,5:1, Akzent 3:1.
- Noch nicht umgefärbt: die Karte selbst und Sonderfarben (Rot/Grün bei Tempo und Tank, Spiele, Wetter-Symbole).

**0.79.0 – Hauptprotokoll vom 21.12. 17:22 und 17:46: OBD-Pause, Suche, weniger Protokoll-Rauschen**:
- **OBD (XTOOL AD20)**: Der Adapter verbindet sich, schickt aber auf keinem Kanal ein einziges Byte. Gekoppelt werden will er auch nicht („AuthFailed“). SailAuto versuchte es trotzdem alle 30 s, die ganze Fahrt lang.
  - Jetzt pausiert OBD nach 3 Runden ohne ein Byte bis zur nächsten Fahrt. Im Protokoll steht dann „spricht vermutlich kein ELM327“.
  - Der AD20 spricht wohl nur das eigene Protokoll der XTOOL-App. Ein ELM327-Adapter (z. B. vLinker, OBDLink) würde gehen.
  - Meldet BlueZ „Not connected“, gibt SailAuto die Verbindung gleich auf, statt ins Leere zu schreiben.
- **Navigation**: Die Suche am Telefon (OSM Scout Server) fand 3× nichts („0 Treffer“). Dann fragt SailAuto jetzt zusätzlich online (Photon).
- **Autoradio**: „Senderliste vom Auto: N UKW-Sender“ stand während der Fahrt alle 15 s im Protokoll. Jetzt steht es höchstens alle 5 Minuten da.
- Testwerkzeuge: Fake-BlueZ kennt den stummen Adapter (Layout „silent“).

**0.78.0 – Protokoll vom 21.12. 17:46: Senderwahl, wenn das Radio nicht läuft**:
- **Autoradio**: Das Auto nimmt die Senderwahl jetzt an. Der Tuner blieb aber auf dem alten Sender. Im Auto lief gerade eine andere Quelle („media“), und das Radio war stumm.
  - Jetzt schaltet SailAuto zuerst UKW auf (Radio_ActivateBand), wenn eine andere Quelle läuft. Dann wartet es, bis das Radio die Quelle ist (höchstens 4 s), und wählt erst danach den Sender.
  - SailAuto prüft, ob der Tuner den Sender wirklich zeigt (6 s). Sonst steht im Protokoll „Tuner blieb auf … MHz“, und SailAuto versucht die nächste Variante.
- **Ton an** (Stumm-Knopf): Läuft im Auto eine andere Quelle, wirkte „Ton an“ nicht (3× gedrückt, nichts passiert). Jetzt schaltet der Knopf dann UKW auf.
- Der Testsimulator kann mit einer anderen Quelle starten und ignoriert die Senderwahl dann wie das Auto.

**0.77.0 – Protokoll vom 21.12. 13:59: Senderwahl aus der Senderliste**:
- **Autoradio**: Ein Sender aus der Senderliste des Autos ließ sich nicht wählen. Das Auto lehnte jeden Befehl mit „invalidParameter“ ab.
  - Vermutete Ursache: Das Auto will bei Radio_TuneStation und Radio_TuneFrequency alle Werte aus seiner Beschreibung, in derselben Reihenfolge. Unbekannte Werte müssen als „keine Daten“ mitkommen. SailAuto schickte nur Frequenz, PI-Code, Band und Name.
  - Jetzt merkt sich SailAuto die Beschreibung, die das Auto zu jedem Befehl liefert, und füllt fehlende Werte als „keine Daten“ auf.
  - Die Werte aus der Senderliste gehen 1:1 zurück, so wie das Auto sie geschickt hat (z. B. Frequenz „9.12E+7“).
  - Lehnt das Auto trotzdem ab, versucht SailAuto der Reihe nach 4 Varianten (Station mit Listenwerten, Station mit Frequenz in Hz, Frequenz allein, Frequenz mit Anzeige „91.2“). Im Protokoll steht dann „Senderwahl klappt mit Variante N“. Diese Variante kommt beim nächsten Mal zuerst.
- Der Testsimulator verhält sich jetzt wie das Auto: Er lehnt Befehle mit fehlenden Werten ab.

**0.76.0 – Protokoll vom 21.12. 13:11: Internet nach WLAN-Wechsel, ExLAP, OBD-Kanäle**:
- **Internet im Auto**: Tanken, Tempolimit und Blitzer liefen 30 s in die Zeitgrenze („abgebrochen“), als das Telefon beim Wegfahren das Heim-WLAN verlor.
  - Ursache: Die offen gehaltenen Verbindungen hingen am toten WLAN.
  - Jetzt verwirft jeder Netzzugang nach einer Zeitüberschreitung oder einem Verbindungsfehler seine alten Verbindungen.
  - Bei einem Wechsel des Telefon-Netzes (WLAN da/weg, connman) baut SailAuto alle neu auf. Im Protokoll steht dann „Telefon-Netz: WLAN weg, Mobilfunk, baue Internetverbindungen neu auf“.
- **ExLAP**: Das Auto antwortete diesmal gar nicht (Fahrt direkt nach dem Start, im Rückwärtsgang), und SailAuto gab nach 24 s auf. Jetzt fragt es 10 Minuten lang alle 20 s weiter, abwechselnd in beiden Formaten.
- **OBD BLE**: Der XTOOL AD20 hat im Nordic-UART-Dienst einen dritten Kanal (6e400004: schreiben + benachrichtigen). SailAuto hört jetzt auf allen Kanälen des Dienstes mit.
  - Kommt kein Byte zurück, probiert es den nächsten Schreibkanal und danach einmal gekoppelt.
  - Im Test mit einem nachgebauten Adapter, der nur auf 6e400004 antwortet, kamen danach alle Werte.

**0.75.0 – Wetter im Auto, YouTube-Abbrüche**:
- **Wetter**: Lief zuhause, im Auto über Mobilfunk nur noch „Socket operation timed out“ bzw. „abgebrochen“, jede Minute (schon im Protokoll vom 21.12.).
  - Ursache: Die Netzverbindung blieb nach dem Wechsel von WLAN auf Mobilfunk hängen.
  - Jetzt baut SailAuto die Verbindung auch nach Zeitüberschreitungen und anderen Netzfehlern neu auf.
- **YouTube**: Videos brachen nach wenigen Sekunden ab („Forbidden“, „Internal data stream error“). Die getrennten Bild- und Ton-Adressen von yt-dlp werden von YouTube oft gesperrt, besonders ohne Deno.
  - Nach einem Abbruch versucht SailAuto es einmal mit einem einfachen Format: ein Stream mit Bild und Ton, 360p.
  - Das Protokoll sagt jetzt, ob der Bild- oder der Ton-Stream abbrach.

**0.74.0 – OBD2 BLE: Fehler sichtbar, Kopplung automatisch**:
- Der Test mit dem XTOOL AD20 Pro zeigt: Er nutzt den Nordic-UART-Kanal (6e400002/6e400003). SailAuto schrieb, es kam aber kein einziges Byte zurück. Fehler von BlueZ wurden bisher verschluckt.
- Jetzt landen im Protokoll:
  - abgelehntes Einschalten der Benachrichtigung oder Schreiben, mit Fehlergrund
  - die Eigenschaften der gewählten Kanäle
  - ob der Adapter gekoppelt ist
  - „kein einziges Byte vom Adapter“
- Verlangt der Adapter eine Kopplung, koppelt SailAuto ihn einmal selbst (ohne PIN) und schaltet die Benachrichtigung danach erneut ein.
- **Drehregler**: Das Protokoll zeigt nur noch die ersten 5 Schritte, danach jeden 100. (vorher eine Zeile pro Raste).

**0.73.0 – OBD2 über Bluetooth LE (Testmodus)**:
- Neu unter Dienste → OBD2-Adapter: **„Bluetooth LE (Test)“**. Gedacht für Adapter, die auch mit dem iPhone gehen, z. B. XTOOL AD20 Pro oder vLinker BLE.
- Nicht koppeln: SailAuto sucht den Adapter selbst, nach dem Namen oder nach der eingetragenen Adresse. Dann verbindet es sich und nimmt den Lese- und Schreibkanal.
- Im Protokoll stehen alle Kanäle des Adapters und seine ersten Antworten, als Hex und als Text.
- Versteht der Adapter ELM327-Befehle, kommen die Werte wie bei WLAN/Bluetooth. Sonst steht im Protokoll: „antwortet, aber nicht wie ein ELM327“.
- Für Tests ohne Hardware: `tools/fake_bluez.py`.

**0.72.0 – Fehlersuche im ganzen Code, OBD2 vorbereitet**: Den ganzen Code nach echten Fehlern durchsucht (24 Funde, alle behoben).
- **Abstürze**:
  - „Neueste Folgen“ antippen, während Sailcast neu lädt
  - Kontakt antippen, während das Telefonbuch neu lädt
  - Beenden während einer WLAN-Sitzung
- **Navigation**:
  - Ein neues Ziel kurz nach dem alten bekam die alte Route (und speicherte sie).
  - Hängende Anfragen (Route, Wetter, Verkehr, Tempolimit) blockierten für immer; jetzt gibt es eine Zeitgrenze.
  - Ohne Netz fragte die Karte die Ortsnamen bei jedem Bild neu ab, das Wetter vervielfachte seine Wiederholungen.
  - Der Kachelspeicher der Rasterkarte wuchs auf langen Fahrten ohne Grenze.
- **ExLAP**: Schließt das Auto die Datenverbindung, wurde nichts neu abonniert (Daten blieben stehen).
- **Favoriten**: Nach einer anderen Suche konnte ein Favorit falsche Koordinaten bekommen.
- **Beim Trennen** laufen Video, Vorlesen und Sendersuche nicht mehr weiter.
- **Vorlesen** hing nicht mehr in einer Endlosschleife.
- **Radio**: Ein gestopptes Radio startet nicht mehr von selbst, ein altes Senderlogo ersetzt nicht mehr das neue.
- **SMS-Antworten** bekommen das richtige Ergebnis.
- **Kontakte** laden auch, wenn das Hilfsprogramm nicht startet.
- **YouTube**: Eine Zeitüberschreitung bei yt-dlp wird jetzt gemeldet.
- **Datenschutz im Protokoll**: Raus sind Suchbegriffe, Positionen und API-Schlüssel (in Fehlermeldungen), Sender- und Liednamen, Tankstellennamen, Listennamen, WLAN- und Bluetooth-Namen, Podcast-Adressen und GPS in der Diagnose-Aufzeichnung.

**OBD2 (vorbereitet)**:
- Einstellung: Dienste → OBD2-Adapter, ELM327 über WLAN oder Bluetooth.
- Gelesen werden Drehzahl, Last, Kühlmittel- und Öltemperatur, Bordspannung, Ladedruck, Verbrauch und Fehlercodes. Nur lesen, nichts löschen.
- Die Werte stehen am Telefon unter Statistik.
- Plan in docs/OBD2.md, Theme-Plan in docs/THEMES.md.

**0.71.0 – Autoradio: Senderliste und Quelle kommen wirklich an**: Die Aufzeichnung vom 21.12. zeigt die eigentliche Ursache: SailAuto hat 148 Werte auf einmal beim Auto abonniert, das Auto hat nur 34 beantwortet und den Rest still verworfen – darunter Senderliste, aktive Quelle und Tuner. Darum fehlten Sender und Liste, der Radiotext lieferte nur Liedtitel. Jetzt gehen die Abos dosiert raus (höchstens 4 offen, das nächste erst nach der Antwort), die wichtigen zuerst (Senderliste, Quelle, Radiotext, Tag/Nacht, Lautstärke, Tempo, Tank); ohne Antwort nach 4 s wird bis zu 3× wiederholt. Im Protokoll: „ExLAP: X von Y Abos bestätigt“.

**0.70.0 – Autoradio: Sender aus der Liste wird gefunden**: Im Protokoll vom 21.12. schaltete SailAuto nach dem Antippen eines Senders 12× weiter und meldete „nicht gefunden“. Beim Durchschalten wurde der RDS-Kurzname aus der Liste des Autos („OE 3“) mit dem Radiotext („HITRADIO OE3“) verglichen – das passt nie. Jetzt gilt ein Listen-Sender als gefunden, sobald das Radio auf seiner Frequenz ist. Mehr Diagnose im Protokoll (nur Anzahlen, keine Sendernamen): ob das Auto Radiotext, Senderliste und direkte Senderwahl anbietet, wie viele UKW-Sender die Liste hat, und warum direkt wählen nicht ging.

**0.69.0 – Aktuelles Ziel unter eigenem Namen merken**: Im Auto während der Route ein **Stern** unter dem ✕ auf der Karte: antippen merkt das Ziel als Favorit (Meldung „Ziel gemerkt“; der Stern verschwindet, wenn das Ziel schon Favorit ist). Am Telefon unter SailAuto → Ziele: Abschnitt „Aktuelles Ziel merken“ zeigt das laufende Ziel, mit Namensfeld („Oma“, „Büro Linz“) und Knopf „Als „…“ merken“. Favoriten lassen sich jetzt **umbenennen** (lange drücken → Umbenennen). **Fix**: Öffnete man am Telefon eine Einstellungsseite, schrieb sie alle Werte neu, und jedes Mal wurde die Anzeige neu bestimmt („Anzeige: dunkel“ 13× im Protokoll). Unveränderte Werte werden jetzt übersprungen, hell/dunkel wird nur bei einem neuen Aussehen sofort neu gesetzt.

**0.68.0 – Fehlersuche: Anzeige und Autoradio**: Alle Seiten im Simulator hell und dunkel durchgeklickt, 15 min Dauerlauf (Speicher bleibt bei ~270 MB stehen), Code-Durchsicht der Radio-Versionen. **Fixes**: Die Leiste links markiert jetzt auch bei Wetter, Notizen, Video, Spiele und Auto-Info „Apps“, beim Autoradio „Musik“ (vorher war gar nichts markiert). Lange Texte werden nicht mehr winzig: erst etwas kleiner, dann zweizeilig in lesbarer Größe, notfalls mit „…“ gekürzt; die Startkarte gibt Interpret und Sender zwei Zeilen, wenn der Titel kurz ist. Video-Liste: Fehler auf Deutsch („Proxy blockiert“, „kein Netz“, „Zeitüberschreitung“) statt englischem Qt-Text. „Automatisch“ hell/dunkel: das Nacht-Signal von Android Auto allein entscheidet wieder erst, wenn es wirklich gewechselt hat (Licht den ganzen Tag an ≠ Nacht); der Lichtsensor über ExLAP gilt sofort. Autoradio: lehnt das Auto einen Senderwechsel als „zu schnell“ ab, wird nur noch einmal wiederholt statt zusätzlich per Frequenz gewechselt; Liedtitel aus dem Internetstream nur noch von einem Sender mit passendem Namen (vorher konnte ein fremder Sender wie Antenne Bayern kommen); Logos und volle Namen hängen am RDS-PI-Code statt nur an der Frequenz (dieselbe Frequenz ist woanders ein anderer Sender); bricht der Logo-Download ab, wird nicht mehr zwei Wochen „kein Logo“ gemerkt.

**0.67.0 – Hell/Dunkel nach dem Lichtsensor des Autos**: „Automatisch“ folgt jetzt dem Tag/Nacht-Design des Auto-Displays (Lichtsensor; ExLAP `displayNightDesign`/`System_DayNight`, alle 3 s gelesen), statt nur dem Sonnenstand: dunkel nach 3 s, hell nach 8 s (Brücken flackern nicht), höchstens alle 10 s ein Wechsel. Ohne ExLAP gilt das Nacht-Signal von Android Auto, ohne beides der Sonnenstand. Nach dem Abstecken entscheidet bei der nächsten Fahrt wieder das Auto. **Fix**: Ohne Netz hat die Stream-Suche für die Liedtitel (0.66.0) radio-browser in Dauerschleife gefragt – jetzt 5 Minuten Pause nach einem Netzfehler.

**0.66.0 – Autoradio: Lied auch ohne Radiotext**: Schickt der Sender im Radiotext kein Lied, holt SailAuto den Titel aus dem **Internetstream** des Senders: Fast alle Sender streamen auch im Netz und schreiben „Interpret - Titel“ in den Stream (ICY-StreamTitle). Die Stream-Adresse kommt von radio-browser (gesucht wie die Logos: Land aus dem PI-Code, voller Name, ORF-Kurznamen). Alle 30 s öffnet SailAuto den Stream nur bis zum ersten Titel (wenige KB, der Ton wird verworfen) und schließt ihn wieder. Wechselt der Titel, während SailAuto zusieht, gibt es auch den Fortschrittsbalken (der Internetstream läuft ein paar Sekunden hinter UKW). Neuer Dienst „Liedtitel fürs Autoradio (Internetstream des Senders)“ auf der Dienste-Seite, abschaltbar; der Sendername geht an radio-browser, der Stream-Server sieht eine kurze Verbindung.

**0.65.0 – Autoradio: Befehle ohne Verlust, Quelle im Auto, Verkehrsfunk**: Schnelles Mehrfach-Tippen (z. B. 3× lauter) ging teilweise verloren – das Auto lehnt Befehle ab, die schneller als ~0,3 s kommen („request_too_fast“, im Protokoll gesehen). SailAuto schickt Befehle jetzt höchstens alle 0,4 s nacheinander und wiederholt einen abgelehnten einmal. Läuft im Auto gerade nicht das Radio (`System_activeSource`), zeigt die Autoradio-Seite „Im Auto läuft: …“ mit Knopf **„Radio an“** (`Radio_ActivateBand` UKW). Läuft eine Verkehrsdurchsage (`Radio_TA`), steht dort „Verkehrsfunk läuft“. Simulator: lehnt zu schnelle Befehle ab wie das Auto.

**0.64.0 – Autoradio: Senderlogos, Liedfortschritt**: Die Senderliste zeigt das **Logo** jedes Senders (radio-browser). Gesucht wird im Land aus dem RDS-PI-Code (A = Österreich, 9 = Slowenien, C = Kroatien, B = Ungarn …), mit dem vollen Namen aus dem Radiotext (SailAuto merkt sich „HITRADIO OE3“ zu 89,2 MHz), bekannten ORF-Kurznamen („OE 3“ → Hitradio Ö3, „RADIO-ST“ → Radio Steiermark) und Umlauten; zuletzt ohne Land. Logos liegen im Cache-Ordner, „nichts gefunden“ wird zwei Wochen gemerkt; ohne Netz wird 5 Minuten nicht gesucht. Das Logo des laufenden Senders erscheint auch groß, wenn es kein Cover gibt. **Wie weit das Lied ist**: Das Auto liefert keine Position. SailAuto schätzt: Beginn = der Moment, in dem der Radiotext auf ein neues Lied wechselt (nur wenn der Sender schon 45 s lief, sonst unbekannt), Länge aus der Cover-Suche (iTunes). Angezeigt als Balken mit „ca. 1:23 / 4:01“ (oder „läuft seit ca. …“ / „Länge …“), auch als dünner Balken im Mini-Player auf der Karte.

**0.63.0 – Autoradio: Senderliste vom Auto, Direktwahl, bessere Sendererkennung**: Die Aufzeichnung vom Touran zeigt: Das Auto schickt doch eine Liste der **empfangbaren UKW-Sender** (`Radio_FMStations`: RDS-Name, Frequenz, PI-Code) und kann per `Radio_TuneStation` **direkt auf einen Sender** schalten (lehnt es das ab, versucht SailAuto `Radio_TuneFrequency`). Die Senderliste zeigt jetzt diese Sender mit Frequenz (4 Spalten, bei vielen Sendern mehrere Seiten), der laufende Sender ist markiert. Ohne Liste vom Auto bleibt die gemerkte Liste mit Durchschalten. **Sendererkennung**: Manche Sender schicken Interpret und Titel als zwei eigene Texte im Wechsel („beyonce“ / „texas hold 'em“) – das wurde als Sendername angezeigt. Jetzt gilt ein Text nur als Sender, wenn er Großbuchstaben hat und zu einem Namen aus der Senderliste des Autos passt („HITRADIO OE3“ ↔ „OE 3“); ohne Liste wie bisher. Zwei kurze Texte im Wechsel werden als Lied erkannt (der längere als Titel), damit gibt es auch dafür ein Cover. Simulator: Senderliste und Direktwahl wie im Touran.

**0.62.0 – Autoradio: Cover, Senderliste, Mini-Player**: Die App „Autoradio“ ist neu gestaltet wie der Musik-Player: links groß das **Cover** des laufenden Lieds, rechts Sender, Titel und Interpret, darunter runde Tasten (Suchlauf, Sender zurück/vor), unten Ton aus, leiser, Lautstärke-Balken, lauter. Das Cover sucht SailAuto anhand von Interpret und Titel aus dem Radiotext (iTunes-Suche, neuer Dienst „Cover fürs Autoradio“, auf der Dienste-Seite abschaltbar); ohne Lied oder Treffer kommt das **Senderlogo** (radio-browser). Es gehen nur Interpret/Titel bzw. Sendername hinaus, nichts wird gespeichert. **Sendererkennung** besser: nach einem Senderwechsel aus SailAuto gilt der nächste kurze Name als neuer Sender, Namen in normaler Schreibung („Antenne Steiermark“) werden erkannt, wenn sie wiederkehren. **Senderliste**: Das Auto schickt keine Liste, darum merkt sich SailAuto jeden Sender, der eine halbe Minute läuft (bis 30). Antippen schaltet „Sender vor“, bis der Name im Radiotext erscheint; Halten entfernt ihn. **Mini-Player**: Läuft am Telefon keine Musik, zeigen Karte (Bild + Sender vor), Startseite (Bild, Sender/Lied, ⏮ Radio ⏭) und Seitenleiste das Autoradio mit Bild. Noch nicht im Auto getestet.

**0.61.0 – YouTube wie FinTube**: Die öffentlichen Piped-Server werden von YouTube meist blockiert. Darum geht YouTube jetzt wie in FinTube über **yt-dlp auf dem Telefon** zuerst (Einstellung „Automatisch“; Piped nur noch als Ersatz und für Trends). SailAuto findet yt-dlp und Deno (das braucht yt-dlp für YouTube) auch im Ordner von FinTube (`~/.local/share/harbour-fintube/bin`): Wer FinTube hat und dort yt-dlp geladen/aktualisiert hat, muss nichts weiter tun – SailAuto startet die Programme nur, ändert dort nichts. Weitere Orte: `~/.local/share/org.roterfux/harbour-sailauto/bin`, `~/.local/bin`, PATH. Abgespielt wird wie bei FinTube mit **Bild und Ton getrennt** (YouTube bietet kaum noch beides in einer Datei): bis 480p, H.264 zuerst (Hardware-Decoder), dann VP9; der Player öffnet beide Adressen und schickt die HTTP-Header mit, für die yt-dlp die Adressen bekommen hat (sonst antwortet YouTube mit 403). Klappt yt-dlp nicht, versucht SailAuto einmal Piped (und umgekehrt).

**0.60.1 – Diagnose Lautstärke-Tasten**: Weil Lautstärke-Tasten und -Drehrad im Auto nicht immer reagieren, schreibt SailAuto jetzt jede Änderung der Auto-Lautstärke ins Protokoll („Lautstärke im Auto: …“): Wert, welche Quelle das Drehrad gerade regelt (Entertainment, SDS = Sprachausgabe, TA = Verkehrsfunk, Navigation, Telefon), ein Hinweis bei Quellenwechsel, und was SailAuto in dem Moment tut (Ton zum Auto, Musik, letzter Piepton, letzter Audio-Fokus). Die Lautstärke wird dafür alle 0,5 s statt alle 3 s abgefragt.

**0.60.0 – App „Autoradio“**: Das Radio des Autos ist jetzt eine eigene App (Apps-Seite und Musik-Seite). Sie zeigt Sender, Titel und Interpret aus dem RDS-/DAB-Text und bedient das Radio über ExLAP-Befehle: Sender vor/zurück, Suchlauf vor/zurück, lauter/leiser, stumm/Ton an, mit Lautstärke-Anzeige (Wert vom Auto, 0–30). Tasten, die das Auto nicht anbietet, sind grau. Die Karte „Autoradio“ auf der Musik-Seite hat ⏮ ⏭ und öffnet beim Antippen die App. Jeder Befehl und die Antwort des Autos stehen im Protokoll („ExLAP: Befehl … angenommen/abgelehnt“); die Beschreibungen aller Radio-, Ton- und Media-Befehle kommen in die Fahrzeugdaten-Aufzeichnung (für Senderliste und Band-Wahl als nächsten Schritt). Sprachaufnahme-Apps und die Jolla-App „Media“ erscheinen nicht mehr im Musikbereich. Noch nicht im Auto getestet.

**0.59.0 – Autoradio auf der Musik-Seite**: Läuft am Telefon keine Musik, zeigt die Musik-Seite jetzt eine Karte „Autoradio“ mit Sender, Titel und Interpret vom Radio des Autos. Die Daten kommen aus dem RDS-/DAB-Text (ExLAP `Radio_Text`), denn `Radio_Tuner` liefert beim Touran nichts. Der Text wechselt zwischen Sendername, „Interpret - Titel“ und Werbesprüchen; SailAuto sortiert das: kurzer Text in Großbuchstaben = Sender (bei Wechsel verschwindet das alte Lied), „ - “ = Lied (verschwindet nach 6 Minuten), Rest = Nebenzeile. Sender und Lieder kommen nicht ins Protokoll. Simulator: `--exlap-set 'URL=a||b||c'` wechselt den Wert alle 3 s.

**0.58.0 – Spiele im Stand**: Neue App „Spiele“ (Apps-Seite) mit zwei ruhigen Spielen, nur im Stand (Parkstellung oder Fahrstatus „steht“); beim Losfahren pausiert das Spiel. *Kugel-Labyrinth*: Finger auf das Brett legen und ziehen – wie ein Joystick kippt das Brett, die Kugel rollt langsam ins Loch unten rechts; Zeit und Bestzeit. *Tresor knacken*: Drehscheibe mit dem Finger im Kreis drehen (oder mit dem Drehregler, falls das Auto ihn meldet), drei Zahlen abwechselnd rechts/links herum finden; bleibt die Scheibe kurz auf der richtigen Zahl stehen, klickt es im Lautsprecher und das Licht in der Mitte leuchtet (das Licht kommt ohne Verzögerung, der Ton etwas später). Bestzeiten werden gespeichert. Simulator: `--tap x,y>x2,y2~s:halten@t` (Ziehen), `--circle`, `--rotary`.

**0.57.0 – Kippen nach Tempo, ruhigere 3D-Gebäude**: Die Karte kippt jetzt
je nach Tempo, gleitend wie das Zoomen: bis 20 km/h flach (wie vor 0.56),
ab 80 km/h stark (weit voraus), dazwischen stufenlos. Die 3D-Gebäude haben
eine Hysterese: an unter 65 km/h, aus über 75 km/h – kein Flackern mehr bei
genau 70. Das Drehen der Karte mit vielen Gebäuden ist flüssiger: Die
Gebäudeliste samt geschätzten Höhen wird nur neu geholt, wenn das Auto ein
Stück weiter ist (oder nach 1 s), die Höhe pro Gebäude nur einmal
berechnet, und während die Karte dreht ohne Kantenglättung gezeichnet. Im
Test knapp halb so viel Rechenzeit, die Spitzen fast weg.

**0.56.0 – Kleinerer Player, Karte stärker gekippt**: Der Player auf der
Karte zeigt nur noch das Cover (mit dünnem Fortschrittsbalken) und
Play/Pause – etwa ein Drittel der bisherigen Fläche. Cover antippen öffnet
die Musik-Seite. Die Karte ist stärker gekippt: Die Straße voraus ist weiter
zu sehen.

**0.55.3 – Hinweis, wenn das Auto das Zertifikat ablehnt**: Lehnt das Auto
die Anmeldung ab (fehlendes oder falsches `cert.pem`/`key.pem`), zeigt das
Telefon eine Benachrichtigung mit Banner – „Zertifikat fehlt" oder
„Zertifikat abgelehnt" – höchstens alle 10 Minuten, obwohl das Auto es alle
paar Sekunden neu versucht. Auf der Startseite der App steht derselbe Hinweis
in Rot, bis eine Anmeldung klappt. Auf dem Auto-Bildschirm geht das nicht:
ohne Anmeldung zeigt das Auto kein Bild von SailAuto.

**0.55.2 – Zertifikat auch aus Dokumente/SailAuto**: Fehlen `cert.pem` und
`key.pem` im App-Ordner (`~/.local/share/org.roterfux/harbour-sailauto/`),
nimmt SailAuto sie aus `~/Documents/SailAuto/`. Dieser Ordner bleibt beim
Löschen der App-Daten erhalten und eignet sich als Sicherung. Das Protokoll
sagt, woher das Zertifikat kommt, oder dass in beiden Ordnern keins liegt.

**0.55.1 – USB-Umschaltung robuster**: Scheitert das Umschalten auf den
Auto-Modus (USB-Zubehör) mittendrin, stellt SailAuto USB sofort wieder her
und startet usb-moded neu – vorher blieb USB (Entwicklermodus, MTP) bis zum
Neustart weg. Der Autostart-Wächter wartet früh beim Hochfahren auf das
USB-Gadget, statt sich alle 5 Sekunden neu zu starten, und liest den
USB-Controller jedes Mal neu; ist keiner da, bleibt USB unangetastet. Der
Dienst hat jetzt ein Neustart-Limit (10 Starts in 10 Minuten).

**0.55.0 – Mehr Überblick bei Karte und Musik**: Auf der Karte steht jetzt
unten rechts ein kleiner Player (Cover, Titel, Interpret, Fortschritt und
Zurück / Pause / Weiter). Antippen von Titel oder Cover öffnet die Musik-Seite.
Auf der Musik-Seite steht während einer Route die nächste Abbiegung mit
Entfernung, Straße und Ankunft; Antippen öffnet die Karte. In der
Seitenleiste zeigt ein grüner Punkt bei „Karte", dass eine Route läuft, und
kleine Balken bei „Musik", dass Musik spielt. Das Feld unten in der Leiste
wiederholt nicht mehr, was die Seite schon zeigt (dann kommt das Wetter).
Wird eine Route neu berechnet, springt die Anzeige nicht mehr von der
Musik-Seite zurück zur Karte.

**0.54.0 – Spar-Trainer und übliches Ziel**: Über dem Tempo-Feld der Karte
steht jetzt der aktuelle Verbrauch als kleine Pille (l/100 km beim Fahren,
l/h im Stand). Farbe im Vergleich zum Durchschnitt: grün sparsam, gelb etwas
mehr, rot deutlich mehr. Meldet das Auto eine Gangempfehlung, steht ↑/↓ mit
Gang dabei (beim DSG meldet das Auto oft keine). Kurze Spar-Tipps als Banner
bei langem Vollgas, langem Leerlauf im Stand oder Dauertempo über 135 km/h –
höchstens einer alle 5 Minuten. Einstellung „Spar-Trainer": aus / nur
anzeigen / mit Tipps. Neu ist auch der Vorschlag „Wie üblich: …?": Fährst du
mehrmals zur ähnlichen Uhrzeit (±75 Min., Werktag bzw. Wochenende) vom selben
Ort zum selben Ziel (mind. 3 Fahrten in 60 Tagen), schlägt SailAuto beim
Start dieses Ziel vor; Antippen startet die Route. Einstellung „Übliches Ziel
vorschlagen". Verbrauch, Pedal und Gang werden dafür vom Auto schneller
abgefragt (alle 0,5 s).

**0.53.1 – Ton nach Anruf, Log ohne Mail-Adresse**: Nach einem Anruf
lehnte PulseAudio kurz ab („Connection refused“) und der Ton blieb bis zum
Fahrtende auf dem Telefon – auch nach dem nächsten Anruf. Jetzt versucht
SailAuto es bis zu 6-mal in ca. 40 s und nach jedem weiteren Anruf wieder.
Benachrichtigungen von Apps, die ein Konto (Mail-Adresse) oder eine Nummer
als Namen schicken, stehen im Protokoll nur noch als „E-Mail-Konto“ bzw.
ausgeblendet.

**0.53.0 – Glättewarnung, Pause, Auto-Check, Tankbuch** (alles in den
Auto-Einstellungen abschaltbar, Daten vom Auto über ExLAP):
- **Glättewarnung**: Außentemperatur ≤ 3 °C → Hinweis „Glättegefahr“ und ein
  Ton, einmal; wieder erst, wenn es zwischendurch über 5 °C hatte.
- **Pause-Erinnerung** (Standard nach 2 h, auch 1,5 h / 3 h / aus): Fahrzeit
  zählt über Verbindungen hinweg, ein Halt ab 15 min gilt als Pause. Dann
  Hinweis mit zwei Tönen und dem nächsten Rastplatz / der nächsten Raststätte
  in Fahrtrichtung (OpenStreetMap, Dienst „Rastplätze“), alle 30 min wieder.
- **Auto-Check**: Tür, Motorhaube oder Kofferraum offen beim Fahren und
  Reifendruck-Warnung → sofort Hinweis mit Ton. Bei „P“: Park-Check mit
  Reifen, offenen Teilen und fälligem Ölservice / Inspektion (≤ 1000 km oder
  ≤ 30 Tage, einmal am Tag). Fenster und Licht meldet ExLAP nicht.
- **Tankbuch**: Steigt der Tankstand im Stand um 8 % oder mehr (auch über eine
  Trennung hinweg), war Tanken. Liter = Anstieg × Tankgröße, Preis von der
  Tankstelle am Standort (≤ 400 m, E-Control), sonst der letzte Preis. Hinweis
  im Auto, in der App unter Statistik → „Tankbuch“ (Monat, Jahr, Liste,
  Verbrauch von Tanken zu Tanken; lange drücken = löschen). Das Protokoll
  enthält keine Tankstellennamen.

Simulator: `tools/hu_sim.py --exlap raw --exlap-set URL=XML` (oder
`--exlap-set @datei`) schickt eigene ExLAP-Werte.

**0.52.0 – TuneBridge nur noch ferngesteuert**: SailAuto baut TuneBridge
nicht mehr nach. Eigenes Abspielen von TuneBridge-Songs (yt-dlp, gespeicherte
Dateien), Offline-Suche und die yt-dlp-Suche aus 0.51 sind raus. TuneBridge
spielt und sucht selbst (mit Cover, Warteschlange, Spotify-Songs) über seine
Auto-Erweiterung (ab TuneBridge 0.9.17, `docs/tunebridge-carlink.md`).
SailAuto zeigt nur TuneBridges Listen und schickt Befehle. Läuft TuneBridge
nicht, startet SailAuto es. Fehlt die Erweiterung: Hinweis „Update nötig“.

**0.51.0 – Online-Suche auch ohne TuneBridge-Erweiterung**: Dein
TuneBridge meldet sich am Telefon ohne Auto-Erweiterung (kein `tunebridge` in
`SupportedUriSchemes`, siehe `docs/tunebridge-carlink.md`). Dann sucht SailAuto
jetzt selbst online mit TuneBridges yt-dlp (`bin/yt-dlp`, sonst SailAutos
yt-dlp aus 0.46.0) und spielt die Treffer im eigenen Player – wie die anderen
TuneBridge-Songs. Startet SailAuto TuneBridge für die Suche, wartet es nicht
mehr 15 s: sobald TuneBridges Player ohne Erweiterung da ist, nach 4 s los.
Nur ohne yt-dlp oder bei Fehler: Suche in geladenen Songs, mit Grund.
Protokoll: „Online-Suche über yt-dlp: N Songs“ (ohne Suchwörter).

**0.50.0 – TuneBridge-Suche findet neue Songs**: „TuneBridge: Suchen“
sucht jetzt online über TuneBridge. Läuft TuneBridge nicht, startet SailAuto
es und wartet bis 15 s auf seine Auto-Schnittstelle. Nur wenn das nicht geht
(TuneBridge fehlt oder Version ohne Auto-Suche), wird in den geladenen Songs
gesucht – dann mit Hinweis „Nur geladene Songs“ und Grund. Das Protokoll
nennt den Weg, aber keine Suchwörter.

**0.49.0 – Piepton bei Blitzer und zu schnell**: Kurze Töne über den
Ansage-Kanal des Autos (das Radio wird kurz leiser, Musik vom Telefon läuft
weiter). Blitzer-Warnung: zwei Töne, bei zu hohem Tempo drei hohe. Zu
schnell (Tempolimit aus OSM/Route): zwei hohe Töne, wenn man 2 s lang mehr
als die Toleranz drüber ist; wieder erst, nachdem man einmal am oder unter
dem Limit war oder ein neues Limit gilt. Im Auto unter Info → Einstellungen
„Piepton zu schnell“: Aus, ab +3 / +5 (Standard) / +10 km/h. Während eines
Anrufs piept nichts.

**0.48.0 – Blitzer**: Feste Blitzer aus OpenStreetMap (Overpass) als
graue Stecknadel mit Kamera und, wenn eingetragen, Tempo-Schild auf der
Karte. Mit Warnung kommt etwa 20 s vorher (mindestens 300 m, höchstens
1 km) ein Hinweis „Blitzer in 250 m – Tempo 30“, bei zu hohem Tempo mit
„zu schnell!“, die Nadel wird rot. Abschnittskontrollen heißen so. Pro
Blitzer einmal, wieder erst nach 2 km Abstand. Im Auto unter Info →
Einstellungen „Blitzer“: Aus (Standard), Auf Karte, Karte + Warnung. Der
Server steht unter Dienste („Blitzer (OpenStreetMap)“). Nur was in OSM
eingetragen ist; mobile Kontrollen fehlen.
**Recht:** In Deutschland und der Schweiz ist die Nutzung von
Blitzer-Warnungen beim Fahren verboten (auch per App), in anderen Ländern
teils ebenso. Einschalten nur, wo es erlaubt ist – die Verantwortung liegt
beim Fahrer.

**0.47.0 – Karte: weiter weg bei Tempo, Tankstellen bei wenig Sprit**:
Die Karte zoomt bis 80 km/h wie bisher, darüber deutlich weiter heraus
(Autobahn, Schnellstraße), damit Ausfahrt und Kurve früher zu sehen sind;
etwa doppelt so viel Umgebung bei 130 km/h. Im Stau auf der Autobahn bleibt
sie nah, es zählt die Geschwindigkeit. „Sicht“ in den Einstellungen
verschiebt das weiter wie gewohnt.
Unter 100 km Reichweite (oder Tankwarnung, ohne Reichweite unter 15 %
Tank) stehen die Tankstellen der Umgebung als Stecknadel mit Preis auf der
Karte, die günstigste grün; geschlossene fehlen. Neu geholt alle 5 km bzw.
10 Minuten, nach dem Tanken verschwinden sie. Im Auto unter Info →
Einstellungen „Tankstellen auf Karte“: Aus, unter 50 / 100 / 150 km.
Preise kommen von E-Control, also nur in Österreich.

**0.46.0 – Video: yt-dlp als zweiter Weg**: Antwortet Piped nicht (oder
von YouTube gesperrt), holt yt-dlp auf dem Telefon die Video-Adresse; ebenso
Suche und YouTube-Playlists. App → Dienste → Video → „Weg zu YouTube“:
„Automatisch (Piped, sonst yt-dlp)“, „Nur Piped“ oder „Nur yt-dlp“ (dann
keine Trends und keine Playlist-Suche). Dort steht auch, ob yt-dlp gefunden
wurde. Abgespielt wird immer eine Datei mit Bild und Ton bis 720p. Der Start
über yt-dlp dauert ein paar Sekunden länger. Im Protokoll stehen nur
Anzahl, Weg und Fehlercode, keine Suchwörter.

yt-dlp installieren (Terminal auf dem Telefon, als normaler Benutzer):

```
mkdir -p ~/.local/bin
curl -L -o ~/.local/bin/yt-dlp https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp_linux_aarch64
chmod +x ~/.local/bin/yt-dlp
```

Neuere yt-dlp brauchen für YouTube zusätzlich Deno (JavaScript); ohne Deno
fehlen oft Formate. Deno daneben legen, SailAuto findet es dort:

```
curl -L -o /tmp/deno.zip https://github.com/denoland/deno/releases/latest/download/deno-aarch64-unknown-linux-gnu.zip
unzip -o /tmp/deno.zip -d ~/.local/bin
```

Ab und zu aktualisieren: `~/.local/bin/yt-dlp -U`. Ein anderer Ort geht
über die Umgebungsvariable `SAILAUTO_YTDLP`.

**0.45.0 – Video: Favoriten, Listen, Vollbild**: Im Player oben der
Stern (Favorit an/aus), das Listen-Symbol (eigene Liste wählen, antippen
nimmt das Video auf oder wieder heraus, „Neue Liste“ fragt den Namen über
die Tastatur) und Vollbild (ohne Leiste und Titel, Steuerung nach Antippen,
wird gemerkt). Oben in der Liste die Reiter „Trends“, „Favoriten“ und
„Listen“. Favoriten und eigene Listen laufen durch: am Ende kommt das
nächste Video, ⏭ springt weiter. Unter „Listen“ sucht „Suchen“ nach
YouTube-Playlists, die man ebenso abspielen kann. Gespeichert wird nur auf
dem Telefon (Titel, Kanal, Video-ID), nichts bei Piped oder YouTube. Eine
geleerte Liste verschwindet.

**0.44.0 – App „Video (Test)“**: Versuch für Videos im Stand, mit einer
YouTube-Oberfläche über Piped (freies YouTube-Frontend mit JSON-API, keine
Google-Anmeldung). Einschalten: App → Dienste → „Video (Piped, YouTube) –
Test“; dann im Auto unter Apps die Kachel „Video (Test)“. Liste mit Trends
(Österreich) und Suche (Tastatur), Vorschaubild, Länge, Kanal, Aufrufe.
Player: Pause, −10/+10 s, Fortschrittsbalken antippen springt. Video läuft
nur in P oder mit Handbremse; beim Losfahren pausiert es, der Ton bleibt
nicht stehen. Weil das Auto das Bild später zeigt als der Ton kommt, lässt
sich das Bild mit −/+ verzögern („Bild +250 ms“, wird gemerkt).
Öffentliche Piped-Server fallen öfter aus: „Automatisch“ probiert der Reihe
nach mehrere, in Dienste kann man eine eigene Adresse eintragen. Ein Test:
auf dem Telefon noch nicht geprüft (Decoder, Bildrate, Ton-Bild-Abstand).

**0.43.0 – App „Nachrichten“**: Im Auto unter Apps die Kachel
„Nachrichten“: alle Benachrichtigungen dieser Fahrt, neueste zuerst
(nur im Speicher, max. 50, „Alle löschen“). Antippen zeigt den ganzen
Text mit „Vorlesen“ (Speech Note). Bei SMS von einer Nummer oder einem
Kontakt zusätzlich „Antworten“ (Schnellantwort mit einem Tipp, läuft über
Telepathy wie die Nachrichten-App, erscheint also im Verlauf) und
„Anrufen“. Mit laufender Route steht „Bin unterwegs, Ankunft ca. …“
zuerst. Eigene Schnellantworten: App → Dienste, eine pro Zeile. Ein
angetippter Hinweis-Banner öffnet die Nachricht. Antworten auf WhatsApp,
Telegram & Co. geht nicht (Sailfish bietet dafür keine Schnittstelle).

**0.42.0 – App „Wetter“**: Im Auto unter Apps die Kachel „Wetter“ (auch
Wetter-Karte/Querinfo antippen). Vier Reiter:
„Jetzt“ (Temperatur, gefühlt, Niederschlag der nächsten 2 Stunden in
15-Minuten-Schritten, Wind/Böen, Feuchte/Taupunkt, Sicht, Luftdruck mit
Tendenz, UV, Luftqualität, Sonnenauf-/-untergang, Straße – letzteres eine
eigene Schätzung aus Temperatur und Niederschlag, kein Messwert),
„Stunden“ (24 h: Temperatur, gefühlt, Regenchance), „7 Tage“ (Tiefst-/
Höchstwert, Regenchance; ICON, ECMWF und GFS werden verglichen: „sicher“ /
„fast sicher“ / „unsicher“) und „Route“ (bei eigener Navigation: Wetter an
Punkten alle ~25 km zur Zeit, wenn man dort ist, Wetter am Ziel und der
eine wichtigste Hinweis unterwegs, z. B. Glätte oder eine Warnung).
Unwetterwarnungen von GeoSphere Austria (nur Österreich; in „Dienste“
abschaltbar): gelb nur auf der Wetterseite, orange/rot zusätzlich als
Banner, Antippen zeigt den Warnungstext. Wetterdaten: Open-Meteo,
Position auf ~10 km gerundet (Warnungen/Ortsnamen ~1 km).

**0.41.6 – App „Tanken“**: Im Auto unter Apps die erste Kachel „Tanken“:
Tankstellen um die aktuelle Position, günstigste zuerst (E-Control,
Österreich; Spritsorte in den Einstellungen). Je Zeile „Ziel“ (Route
dorthin) und, wenn schon eine Route läuft, „+ Stopp“: die Tankstelle wird
Zwischenstopp, danach geht es zum alten Ziel weiter. Die Liste lässt sich
jetzt auch während einer Route öffnen.

**0.41.5**: Leiste auch oben möglich (Links / Unten / Oben; im Auto Info →
Einstellungen → „Leiste“, in der App unter Ziele). Oben gleitet sie bei
Annäherung von oben herein; Tippen an den oberen Rand holt sie auch.

**0.41.4**: Großes weißes Pause-Zeichen mitten auf der Karte (GPU, Leiste
sichtbar): nach dem eigenen OpenGL-Bild der Karte blieben Grafik-Zustände
zurück, und Qt zeichnete das nächste Symbol (Pause im Musik-Kästchen der
Leiste) falsch. Jetzt wird der Zustand vollständig zurückgegeben, und alle
Symbole werden einmal als Bild erzeugt und nur noch kopiert (auch schneller).

**0.41.3**: 3D-Gebäude sahen hohl aus („innen nach außen“): die Wände
wurden in falscher Reihenfolge gezeichnet und die letzte fehlte. Jetzt nur
die sichtbaren Wände, hinten zuerst, alle Seiten geschlossen.

**0.41.1 – Leiste unten, Favoriten, Routen offline** (0.41.0 baute nicht):
- *Leiste unten* (Wahl: Links / Unten, im Auto Info → Einstellungen →
  „Leiste“, in der App unter Ziele): Uhr mit Netz/Akku, die fünf Seiten und
  rechts nächste Abbiegung, Musik oder Wetter in einer Zeile; die Karte wird
  breiter. „Leiste bei Annäherung“ gilt auch hier (sie gleitet von unten).
- *Favoriten*: in der App unter Ziele Name + Adresse anlegen (oder „Aktuelles
  Ziel merken“), lange drücken löscht. Im Auto: Karte → Ziel → ★ oben in der
  Liste. Beim ersten Mal wird gesucht, danach kennt SailAuto den Ort und
  rechnet sofort.
- *Routen offline*: Jede berechnete Route wird am Telefon gespeichert; ist
  später kein Routendienst erreichbar und du bist auf ihr (300 m), nimmt
  SailAuto sie. Kartenkacheln entlang der Route bleiben 3 Monate nach der
  letzten Nutzung (genutzte werden wieder frisch); älteres wird gelöscht,
  Jüngeres nur über 1,5 GB.

**0.40.8 – Nachrichten vorlesen**: Mit der App Speech Note (harbour-dsnote,
eine deutsche Stimme darin laden) liest SailAuto neue Benachrichtigungen vor:
Sprachtaste am Lenkrad oder die 🔔 unten rechts im Auto (mit Anzahl);
nochmal drücken stoppt. Antippen eines Hinweises liest genau diesen vor.
Musik pausiert solange und läuft danach weiter. Startet Speech Note bei
Bedarf selbst (--service). Abschaltbar: Dienste → „Nachrichten vorlesen“ /
„Sprachtaste liest vor“, im Auto Info → Einstellungen → „Vorlesen“.

**0.40.7 – Seitenleiste bei Annäherung**: Die Leiste links verschwindet,
Karte und Seiten nutzen die ganze Breite. Kommt eine Hand zum Display
(Näherungssensor, VW) oder tippt man an den linken Rand, gleitet sie herein;
4 s nach dem Wegnehmen geht sie wieder. Abschaltbar (Info → Einstellungen →
„Leiste bei Annäherung“, App: Ziele/Aussehen). Ohne Näherungssensor bleibt
die Leiste immer da.

**0.40.5**: ExLAP fragt beim Auto die Beschreibung der Navigations-Befehle
ab (Nav_StartGuidance, Nav_ResolveAddress, Nav_GpxImport …, nur lesen) und
schreibt sie in die Aufzeichnung: Vorbereitung, um ein Ziel an die
eingebaute VW-Navigation zu geben (Pfeile im Tacho-Display).

**0.40.4**: 3D-Gebäude vor der Route werden durchsichtig, und die Route wird
über den Gebäuden noch einmal blass gezeichnet: man sieht sie auch hinter
Häusern.

**0.40.3 – Näherungssensor, Gebäudehöhen**: Der Touran meldet über ExLAP,
wenn eine Hand zum Display kommt (wie im VW-Menü). SailAuto schaltet dann
sofort auf volle Bildrate (Tippen reagiert schneller) und blendet beim
Fahren den „Ziel“-Knopf auf der Karte erst bei Annäherung ein (4 s nach dem
Wegnehmen wieder aus; Antippen geht immer; abschaltbar). 3D-Gebäude: in
OpenStreetMap haben nur manche Gebäude eine Höhe (Zürich-Test: 137 von 598);
die anderen bekommen jetzt eine Höhe nach Grundfläche (Schuppen 3 m, Haus
5–8 m, Wohnblock 12 m, Halle 9 m) mit etwas Abwechslung. Das Protokoll
nennt die Zahlen für deine Gegend.

**0.40.2 – Fahrt-Rückblick**: Am Ziel (eigene Navigation) oder beim
Einlegen von P (ab 1 km, einmal pro Fahrt) zeigt das Auto eine Karte: Strecke
und Zeit, Ø/max Tempo, Verbrauch mit Litern und Kosten gegen deinen Schnitt,
kräftiges Bremsen/Gasgeben, Kurven-g, Effizienz als Ring und ein Tipp.
Antippen schließt, sonst nach 45 s weg. Abschaltbar: im Auto Info →
Einstellungen → „Fahrt-Rückblick“, in der App auf der Seite Fahrten.

**0.40.1 – Effizienz und mehr Statistik**: Effizienz-Wert 0–100 pro Fahrt:
Verbrauch gegen den eigenen Schnitt (50), Sanftheit – starkes Bremsen,
Beschleunigen, Kickdown pro 10 km aus den Beschleunigungswerten des Autos
(30) – und Fahrprofil (Ø-Tempo, Kurzstrecke; 20), mit Tipp, wo am meisten
verloren ging. Statistik-Seite: Monat (km, Fahrten, Stunden, Liter, €,
CO₂), Rekorde (längste, sparsamste, schnellste, kälteste, sanfteste Fahrt),
„Wann du fährst“ (Wochentag × Uhrzeit), Vorschau (nächstes Tanken,
Ölservice), Strecke als Anteil an Erde und Mond. Im Auto: Monatszeile mit
Effizienz im Reiter Statistik.

**0.40.0 – Statistik**: Jede Fahrt merkt sich jetzt auch Verbrauch (Wert
„seit Start“ des Autos), Tank von–bis, Kilometerstand und Außentemperatur;
dazu einmal pro Minute ein Verlaufspunkt (Tank, Langzeitverbrauch,
Temperatur, Tempo; `samples.json`, bleibt am Telefon). App: Pull-down
„Statistik“ mit Diagrammen (Verbrauch und Strecke pro Fahrt, Tank,
Langzeitverbrauch und Außentemperatur über 7 / 30 / 365 Tage), darunter die
Info-Seite aus dem Auto und alle Fahrzeugwerte. Im Auto: Info-Seite → neuer
Reiter „Statistik“ (Verbrauch der letzten Fahrten). Fahrten-Liste zeigt
l/100 km.

**0.39.5 – Touran-Daten**: ExLAP läuft im Touran (Anmeldung, ~200 Werte).
Der Touran meldet keine Reichweite: SailAuto rechnet Füllstand × Tankgröße
(einstellbar, 58 l) ÷ Langzeitverbrauch („ca. 1090 km“). Die Tankwarnung des
Autos löst den Tankstellen-Hinweis ebenfalls aus. Info-Seite: Reichweite,
Tank, Außentemperatur, Verbrauch. Befehle (Radio, Medien) werden nicht mehr
abonniert, die Aufzeichnung schreibt nur geänderte Werte (statt ~12 MB/h).

**0.39.4**: Nach einem Anruf blieb die Musik (z. B. SailWave) am Telefon:
das Telefon schiebt Töne beim Verlassen des Anrufmodus noch hin und her, und
SailAuto gab nach drei Versuchen auf. Jetzt: Umleitung erst 3 s nach dem
Anruf, dann Nachkontrolle; alle 5 s wird geprüft, ob etwas außerhalb des
Autos spielt, und nach 10 s erneut versucht statt aufzugeben.

**0.39.3**: 3D-Gebäude früher: bis 70 km/h und bis ~350 m weit (neue
Kacheln werden verteilt gelesen, kein Ruckler). Karte zoomt bei Tempo weniger
weit heraus (16,9 bei 50, 16,2 bei 100 km/h) und beim Bremsen doppelt so
schnell wieder herein. Sailcast: Links der App selbst (GitHub, .rpm) gelten
nicht mehr als Abo, Datenbanken werden vor Einstellungsdateien gelesen;
findet sich nichts, listet das Protokoll die Dateien. ExLAP: jeder
Anmeldeschritt steht im Protokoll, „Init“ wird auch vor der Verbindungs-
bestätigung angenommen. „kein GPS“ nur noch einmal pro Minute im Protokoll.
Radio: kann „Weiter“ nicht umschalten, steht der Grund im Protokoll.

**0.39.2**: Testbuilds nur noch für aarch64 (Xperia 10 III und andere 64-Bit-Telefone).

**0.39.1**: ExLAP-Anmeldung klappte im Touran nicht (das Auto schloss die
Verbindung alle paar Sekunden): das Auto schickt „Init“ und „Alive“ ohne
Sitzungsnummer, SailAuto antwortet jetzt darauf. Sailcast: kam statt des Feeds
eine Webseite, nimmt SailAuto den dort verlinkten Feed; ohne Folgen steht im
Protokoll, was stattdessen kam (und die Adressen aus Sailcast). SailWave:
sucht die Senderliste breiter (jede Datenbank der App); findet sie nichts,
steht im Protokoll, welche Dateien es gibt.

**0.39.0 – Fahrzeugdaten, Tanken, Gelände, 3D**:
- *Fahrzeugdaten (VW, Audi, Skoda, Seat)*: SailAuto öffnet den Datenkanal des
  Autos (ExLAP), meldet sich mit den bekannten öffentlichen Zugängen an und
  abonniert alles, was das Auto anbietet (alle 3 s). Alles kommt zur Auswertung
  in `~/Documents/SailAuto/Fahrzeugdaten/exlap-*.log` (die letzten 20).
  Genutzt werden schon: Reichweite, Tank, Außentemperatur (Info-Seite im
  Auto, Zeile „Fahrzeug“). Schalter: Dienste → Fahrzeugdaten.
- *Tanken*: Karte → Ziel → „Tanken“ zeigt die Tankstellen in der Nähe, die
  günstigste zuerst (Spritpreise: E-Control, nur Österreich); antippen =
  Route. Meldet das Auto weniger als 80 km Reichweite (einstellbar), kommt
  einmal pro Fahrt ein Hinweis mit der günstigsten; antippen öffnet die Liste.
- *Hangschatten* (Schalter, aus): Berge und Täler leicht schattiert, aus
  freien Höhendaten (Terrain Tiles), am Telefon gespeichert.
- *3D-Gebäude* (Schalter, aus): Gebäude als Blöcke rund ums Auto, unter
  50 km/h und nah.
- *Einstellungen im Auto*: Info-Seite (Uhr antippen) → „Einstellungen“:
  Anzeige, Karte, Hangschatten, 3D-Gebäude, Sprit, Tankwarnung, Hinweise,
  Stromsparen.

**0.38.1**: Karte dreht in Kurven gleichmäßig statt in Rucken: ohne
Gyroskop-Daten des Autos rechnet SailAuto die Drehrate aus den GPS-Richtungen
und dreht zwischen den Positionen weiter; Sprünge zur neuen Position werden
über ~0,5 s weich ausgeglichen. „Schlicht“ zeigt wieder etwas mehr: Feldwege
(dünn gestrichelt), Zufahrten in voller Breite und mit Namen, Ansicht etwas
näher.

**0.38.0 – Podcasts und SailWave im eigenen Player**: Wählt man im Auto
SailWave oder Sailcast als App, öffnet SailAuto deren Liste und spielt selbst
(die Apps lieferten im Auto keinen Ton bzw. keine Länge). SailWave: Weiter /
Zurück (Tasten, Lenkrad) schalten durch deine SailWave-Sender; in der Liste
oben „Sender wechseln“. Podcasts (Abos aus Sailcast): „Neueste Folgen“ aus
allen Abos, je Folge „neu“ / „weiter bei 12:30“ / „gehört“; die Stelle wird
gemerkt (alle 10 s, bei Pause, beim Trennen) und beim nächsten Abspielen
fortgesetzt; nach einer Folge kommt die nächste ungehörte; „Folge als gehört
markieren“ in der Liste. Feeds werden am Telefon gespeichert: ohne Netz gibt
es die letzte Folgenliste.

**0.37.2**: Info-Seite im Auto (Uhr antippen): Schalter „Auto | Hell |
Dunkel“ in der Zeile Anzeige – Nachtmodus direkt im Auto an/aus, gilt wie
„Aussehen“ in der App.

**0.37.1**: Karte blieb beim OSM Scout Server hängen („Kacheln fehlen …
Connection refused“), wenn Kacheln aus dem Speicher am Telefon kamen oder der
Server sich beendet hatte – jetzt Wechsel zur Online-Karte (nicht bei „Nur
Telefon“). Wetter: nach einem Fehler (z. B. „Network session error“ nach
Netzwechsel) neuer Versuch nach 1 min mit frischer Verbindung statt erst nach
15 min. Sailcast: Feeds ohne Folgen werden nach 2 min neu gelesen (sonst blieb
die geschätzte Länge leer), Feed-Fehler stehen im Protokoll.

**0.37.0 – Hell/dunkel und Dienste**: Das Licht-Signal des Autos zählt erst,
wenn es 10 s (dunkel) bzw. 30 s (hell) gleich bleibt – Flackern (Brücken,
Lichtautomatik) wird übergangen. Um die Dämmerung schaltet die Anzeige nicht
hin und her (Schwelle mit Abstand, höchstens alle 30 s). Karte und Tasten
wechseln gemeinsam (die Tasten warten auf das neue Kartenbild). Beim Start
gilt der letzte Zustand, bis Sonne oder Auto etwas sagen. „Aussehen“ hat jetzt
auch „Nur Sonnenstand“ und „Nur Auto“. Info-Seite im Auto: „Anzeige: dunkel ·
Sonne −5°“ (warum) und „Dienste“.
Neue Seite **Dienste** (Pull-down): je Server (Route, Adresssuche, Ortsnamen,
Karte, Ortsschilder, Wetter, Radio, Verkehr) Automatisch / Nur Telefon (OSM
Scout Server) / Nur online / Eigene Adresse / Aus, mit „Testen“ (antwortet?
wie schnell?). Schalter „Nur offline“: nichts geht ins Internet. Schalter für
TuneBridge, Sailcast, SailWave, Kontakte, Benachrichtigungen. Unten: was auf
dem Telefon gefunden wurde (Video-Chip, OSM Scout Server, Pure Maps, …).

**0.36.0**: Protokoll bleibt: jede App-Sitzung als Datei in
`~/Documents/SailAuto/Protokolle/` (die letzten 30), in der App unter
Protokoll → „Frühere Protokolle“ (antippen = ansehen, kopieren). Karte: fehlen
Kacheln länger als 3 s, steht oben „Karte lädt (n Kacheln fehlen)“ bzw. der
Fehler, und einmal pro Minute im Protokoll; hängendes Zeichnen wird nach 10 s
neu gestartet; GPU-Zustand vor dem Kartenbild sauber gesetzt. SailWave/Radio:
Senderadressen, die Listen sind (.pls/.m3u/.asx), werden aufgelöst und der
Stream darin gespielt (vorher Stille). TuneBridge: kennt TuneBridge
`tunebridge:fetch` nicht, bietet die Liste nach 4 s „Liste laden“ an (spielt den
ersten Song, dann erscheinen alle).

**0.35.1**: Fortschritt lief nicht bei Playern, die die Position in ms oder
Sekunden statt µs melden (sah aus wie stehengeblieben). SailAuto erkennt die
Einheit jetzt am Tempo, mit dem die Position wächst (Protokoll: „meldet die
Position in ms“).

**0.35.0 – Fahrten**: Pull-down „Fahrten“ in der App. Jede Verbindung mit dem
Auto ist eine Fahrt (Abbruch und Neuverbindung innerhalb 5 min = dieselbe
Fahrt): Datum, Uhrzeit von–bis, Start → Ziel (Straße, Ort), km (Radtempo des
Autos, ohne Sensor GPS), Fahrzeit, Ø- und Höchsttempo; oben Summe der letzten
7/30 Tage. Pull-down „Als CSV speichern“ (`~/Documents/SailAuto/fahrten.csv`,
für Excel/LibreOffice) und „Alle Fahrten löschen“. Schalter „Fahrten
aufzeichnen“ (Standard an). Gespeichert nur am Telefon (`trips.json`, höchstens
500 Fahrten); für die Straßennamen gehen Start- und Endpunkt an Photon (wie bei
der Zielsuche), im Protokoll stehen keine Koordinaten.

**0.34.0**: Sailcast meldet keine Länge: SailAuto sucht die Folge (Titel) in
den Feeds deiner Abos und nimmt `itunes:duration` → Fortschrittsbalken und
„noch ca. 39:23“ (geschätzt; Werbung/Intro kann abweichen). Die Feeds werden
dafür einmal still geladen. Spielt Sailcast, stehen unter „Liste“ gleich deine
Abos oben (Abo → Folgen → antippen spielt im SailAuto-Player).

**0.33.0**: Hell/dunkel „Automatisch“ nach dem Sonnenstand am Ort (dunkel ab
3° unter dem Horizont, jede Minute geprüft). Das Nachtsignal des Autos zählt
zusätzlich, sobald es während der Fahrt wirklich umschaltet (Tunnel); ein Auto,
das immer dasselbe meldet (z. B. Licht an), entscheidet nicht mehr allein. Die
Karte folgt dem gewählten Aussehen („Immer hell“ = helle Karte). Im Protokoll:
„Anzeige: hell/dunkel (Grund)“.

**0.32.0**: Leiste breiter (104 px), größere Schrift in Leiste und Karten.
Karte: hängende Kachel-Anfragen brechen nach 15 s ab (blockierten sonst alle
weiteren), fehlende Kacheln werden alle 5 s neu angefragt (auch im Stand),
beim Herauszoomen springen die gespeicherten z14-Kacheln ein, und eine
fehlgeschlagene GPU-Textur (zeigte schwarz) wird erkannt: dann CPU, nach 3
Fehlern für immer. TuneBridge: noch nie geöffnete Liste → SailAuto bittet
TuneBridge per `tunebridge:fetch` um die Liste und zeigt die Songs, sobald
sie da sind („Abspielen“ geht sofort); braucht TuneBridge mit Auto-Steuerung
(siehe `docs/tunebridge-carlink.md`).

**Icons (ab 0.31.0)**: alle Knöpfe im Auto mit Symbolen (Musik, Blättern,
Telefon-Reiter, Anrufe, Lautstärke, Info, Banner), dazu in der App am Telefon
Symbole an Seitenköpfen, Abschnitten und Schaltern. Symbole: Material Design
Icons (Apache 2.0), gezeichnet aus Pfaden (`src/ui/mdi.cpp`, in QML über
`image://mdi/<name>`).

- **Statusleiste** im Auto (ab 0.28.0 oben in der Leiste links): Akku in % (grün = lädt, rot < 20 %),
  Mobilnetz (Balken, 2G–5G, R = Roaming), WLAN, Bluetooth (blau = Gerät
  verbunden), Uhr. Quellen: sysfs, oFono, ConnMan, BlueZ; alle 10 s.
- **Apps**: neue Kachel „Apps“ im Auto. Welche Apps dort stehen, legst du am
  Telefon fest: Pull-down „Apps fürs Auto“ (Musik-/Radio-Apps sind
  vorausgewählt). Antippen im Auto startet die App am Telefon; bei Musik-/Radio-
  Apps springt das Auto auf „Musik“ und steuert den Player dieser App (MPRIS).
  Die App selbst im Auto anzeigen geht unter Sailfish nicht.
- **Benachrichtigungen** (Schalter „Benachrichtigungen im Auto“, Standard an):
  neue Benachrichtigungen als Banner, 8 s, Antippen schließt. Der Text
  erscheint nur, wenn das Auto „steht“ meldet (Fahrstatus-Sensor), sonst nur
  App und Titel. Die App liest sie als D-Bus-Monitor mit. Im Log stehen nur
  App und Länge, nicht der Inhalt.

## Eigene Navigation (ab 0.15.0)

Standard: SailAuto navigiert selbst (Schalter in „Ziele“). Ziel im Auto wählen
(Zuhause/Arbeit/Adresse/Kontakte/letzte Ziele) → Route sofort, ohne Telefon.
Route: offline über OSM Scout Server (`/v2/route`, Valhalla), sonst online über
den Valhalla-Server der FOSSGIS (OpenStreetMap). Anzeige: nächstes Manöver mit
Entfernung und Straße (oben links), Restweg/-zeit/Ankunft klein oben rechts
mit rundem ✕ zum Beenden, blaue Routenlinie auf der Live-Karte. Weicht man ab (3 Messungen > 45 m), wird neu berechnet.
Position: Auto-GPS, sonst Telefon-GPS. Noch keine Sprachansagen.

Karte (ab 0.18.0): selbst gezeichnet aus Vektorkacheln (OpenMapTiles-Schema),
offline von OSM Scout Server (`/v1/mbgl/tile`), sonst online von OpenFreeMap
(ohne Schlüssel), sonst Bildkacheln von openstreetmap.org. Tag- und Nachtfarben
wie bei OsmAnd. Schrift wie bei OsmAnd erst nach dem Kippen, immer aufrecht und
ohne Überlappung, nach Wichtigkeit: Orte, Straßennamen entlang der Straße (nur
wo sie gerade genug ist), Straßennummern als Schild (A1, B17), Seen. Nah am Auto
größer. Der Kartenaufbau läuft im Hintergrund, das Bild hängt nie.
Ab 0.19.0: eigene Position als kleines 3D-Auto (von hinten, perspektivisch zur
Karte), Karte 1,5-fach schärfer gezeichnet, größere Schrift. Einstellungen am
Telefon (Ziele → Karte im Auto): Auto oder Pfeil, Ausschnitt Nah/Normal/Weit,
Karte flüssig (volle Bildrate) und Stromsparen.
Ab 0.19.1 für Linkslenker: Blättern in Listen, „Liste“, „Radio & Musik“ und „Ziel“
liegen links, näher am Fahrer; Auto-Symbol kleiner.
Ab 0.27.0: Gyroskop des Autos (Sensor 20): die Karte dreht in Kurven sofort mit,
im Tunnel ohne Route folgt die geschätzte Position der Kurve; die Achsrichtung
wird gegen das GPS gelernt. GPS-Satelliten (Sensor 21): „GPS schwach (n)“ über
dem Tempo bei weniger als 4 Satelliten, „ohne GPS“ beim Schätzen. Der
Hersteller-Kanal des Autos (VW, Android-Auto-Feld 12) wird mit Name und Daten
ins Protokoll geschrieben.
Ab 0.26.0: Spurempfehlung unter dem Abbiegehinweis (Spuren aus OpenStreetMap
`turn:lanes`, von Valhalla im OSRM-Format geholt; zu nehmende Spuren kräftig,
andere blass; ab 1,5 km vor dem Abbiegen). Stau-Zeitverlust (TomTom) steckt in
Restzeit und Ankunft, „+5 min Stau“ in Orange.
Ab 0.30.0: Karte „Schlicht“ (Standard, in „Ziele“ → „Kartendetails“): nur
Straßen, Wasser und Grün; keine Gebäude, Flächen, Wege, Bahngleise, kleinen
Bäche und Namen kleiner Wege/Viertel. Hauptstraßen etwas breiter, Ränder
deutlicher. „Ausführlich“ = alles wie bisher.

Ab 0.22.1: Karte offline. Vektorkacheln von OpenFreeMap bleiben am Telefon
(`~/.cache/harbour-sailauto/vt`, höchstens 400 MB, älteste fliegen zuerst). Bei
Routenstart wird die ganze Strecke vorgeladen (Einstellung „Karte entlang der
Route vorladen“). Ohne Internet: Kacheln aus dem Speicher, letzte Kartenadresse
gemerkt.
Ab 0.22.0: Tempolimit als Schild neben dem Tempo (OpenStreetMap maxspeed über
Valhalla `trace_attributes`: offline OSM Scout Server, sonst FOSSGIS). Mit Route
für die nächsten 50 km im Voraus, ohne Route alle 15 s aus den letzten
Positionen. Zu schnell (> Limit + 3): Tempo rot.
Ab 0.21.1: Zoom stufenlos nach Tempo (langsam = näher, schnell = weiter weg),
Tempo unten links, Ziel als Stecknadel mit Zielflagge.
Ab 0.19.2 im Tunnel (kein GPS > 2 s): das Auto fährt mit der Geschwindigkeit
weiter (Tacho-Sensor des Autos, sonst letzte GPS-Geschwindigkeit), bei aktiver
Route entlang der Route, sonst geradeaus; die Navigation zählt mit. Wiederholt
das Auto nur die alte Position, gilt das auch als „kein GPS“. Höchstens 10 min.

### Stau und Unfälle (ab 0.21.0)

Mit eigenem, kostenlosem TomTom-Schlüssel (developer.tomtom.com, ohne
Kreditkarte; Einstellungen → „Stau und Unfälle“): während der eigenen
Navigation alle 5 min die Verkehrsmeldungen für die nächsten 60 km der Route
(TomTom Traffic Incidents, ~12 Abfragen pro Fahrstunde, Zähler pro Monat in den
Einstellungen). Nur Meldungen auf der Route und in Fahrtrichtung zählen (Stau
auf der Gegenfahrbahn nicht). Im Auto: Warnkarte unter dem Abbiegehinweis
(„Stau in 2,4 km · 1,8 km lang · +7 min · A1“), Stau orange/rot auf der Route,
Unfälle als roter Punkt; auf anderen Seiten einmal als Banner.

## Navigation mit Pure Maps

Ab 0.7.0. Die Seite „Navigation“ im Auto zeigt, was Pure Maps am Telefon
navigiert (über dessen D-Bus-Schnittstelle): Abbiege-Symbol (aus Pure Maps),
Entfernung, Straße, Anweisung, unten Restweg, Restzeit, Ankunft und Fortschritt.
Startet eine Route, springt das Auto auf diese Seite; auf anderen Seiten steht
das nächste Manöver klein oben links. Läuft Pure Maps nicht, gibt es einen
Knopf „Pure Maps starten“. Ziel wählen weiterhin am Telefon.
Sprachansagen von Pure Maps laufen mit „Telefon-Ton ins Auto“ über den
Medienkanal ins Auto (eigener Ansagekanal: später).

**Ziel eingeben (ab 0.10.0):** Ohne Route zeigt die Seite „Navigation“
Zuhause, Arbeit (am Telefon: Pull-down „Ziele“), „Adresse eingeben“ (Tastatur,
nur im Stand), „Kontakte“ (Kontakte mit Adresse) und die letzten 5 Ziele.
Antippen schickt die Adresse an Pure Maps (startet es bei Bedarf). Pure Maps
erlaubt von außen nur „Suchen“: am Telefon das Ergebnis antippen und „Route“,
dann im Auto „Route bereit – Navigation starten“.

**Ziel im Auto wählen (ab 0.12.0):** Suche über OSM Scout Server (offline,
`/v1/search`, nach Position gewichtet); die Treffer stehen im Auto, Antippen
schickt den Punkt an Pure Maps (ShowPoi). Am Telefon bleibt ein Tipp auf
„Navigieren“, dann im Auto „Navigation starten“. Ohne OSM Scout Server sucht
Pure Maps wie bisher am Telefon.

**Live-Karte (ab 0.11.0, optional, Pull-down „Ziele“ → „Live-Karte“):** Karte
geneigt (3D), Fahrtrichtung oben, Auto unten in der Mitte, Position vom GPS des
Autos, sonst (ab 0.12.0) vom Telefon-GPS; zwischen den Messungen weitergerechnet, Zoom nach Tempo. Kacheln von
OSM Scout Server (`http://127.0.0.1:8553/v1/tile?…`, Adresse änderbar), Tag/Nacht
folgt dem Auto. Mit Route: Abbiege-Karte oben links, Restweg unten links.
Gezeichnet mit QPainter (kein OpenGL); braucht spürbar Rechenleistung.

OSM Scout (Karry) bietet keine Navigationsdaten über D-Bus an, nur
„Seite öffnen“ und „Geo-Link öffnen“ – deshalb Pure Maps.

## Anrufe und Parkplatz

Ab 0.8.0.

- **Eingehender Anruf**: Musik pausiert, das Auto zeigt den Anrufer
  (Name und Bild aus dem Adressbuch, sonst Nummer) mit vier Knöpfen:
  **Ablehnen**, **Stumm** (Klingelton aus, Musik bleibt aus), **Stumm + Musik**
  (Klingelton aus, Musik läuft weiter), **Annehmen**. Nach „Stumm“ bleibt unten
  eine Leiste mit Annehmen/Ablehnen. Während des Gesprächs: Leiste mit Dauer und
  „Auflegen“. Lenkrad: Hörer-Taste = annehmen, Auflegen-Taste = ablehnen/
  auflegen. Danach läuft die Musik weiter; verpasste Anrufe als Banner.
  Der Gesprächston läuft wie bisher über Bluetooth (Freisprechen des Autos).
  Technik: Sailfish-voicecall-Dienst (D-Bus), Adressbuch über QtContacts.
  Im Log steht nur der Zustand, nicht die Nummer.
- **Telefonbuch** (ab 0.9.0, Kachel „Telefon“ im Auto): Reiter „Favoriten“
  und „Alle“ mit Bild (sonst Initialen), Name und Nummer; blättern per Wischen
  oder mit den Pfeilen. Kontakt antippen → alle Nummern als große Knöpfe
  „Anrufen · Mobil/Privat/Arbeit“; „Zurück“ führt erst zur Liste. Gewählt wird
  über den voicecall-Dienst (erste SIM); unten erscheint „Wählt: Name“ mit
  „Auflegen“. Favoriten = in „Personen“ am Telefon als Favorit markiert;
  ab 0.9.2 als große Kacheln (3×2, blättern mit Pfeilen), eine Nummer = Antippen
  ruft sofort an. Apps aus der Kachel „Apps“ werden nur einmal gestartet.
  Im Log nur Anzahlen, keine Namen/Nummern.
- **Zuletzt** (ab 0.10.0): dritter Reiter im Telefonbuch mit der Anrufliste
  (rot = verpasst, Pfeil = ein-/ausgehend, Name aus dem Adressbuch, Zeit).
  Antippen ruft zurück. Gelesen vom selben Helfer aus der Sailfish-Anrufliste.
- **Musik-Listen** (ab 0.10.0): Knopf „Liste“ auf der Musikseite zeigt
  Playlists und Titelliste des Players (MPRIS Playlists/TrackList), Antippen
  spielt. Bietet ein Player das nicht an, sagt das Auto das; im Log steht, was
  der Player kann.
- **Wo steht mein Auto?** Die App fragt die GPS-Position des Autos ab (Sensor
  LOCATION) und merkt sich die letzte beim Trennen. Am Telefon: Abschnitt
  „Auto geparkt“ mit Uhrzeit, „Auf Karte zeigen“ (geo:-Link → Pure Maps /
  OSM Scout) und „Kopieren“. Koordinaten stehen nicht im Log.

## Eigener Player: Radio & Musik

Ab 0.13.0. Die Musik-Apps geben keine Listen heraus, deshalb hat SailAuto einen
eigenen Player (GStreamer, erscheint als MPRIS-Player „SailAuto Radio & Musik“,
also mit Lenkradtasten, Fortschritt usw.). Im Auto: Musik → „Liste“ (oder
„Radio & Musik“ ohne Player):

- Radio: Favoriten, Beliebt (meistgehörte Sender des Landes), Radio suchen
  (Tastatur, nur im Stand). Quelle: Radio-Browser-Verzeichnis (online).
  Beim Hören: Liste → „★ Sender merken“. ⏮/⏭ wechseln zwischen Favoriten.
- Musik: Ordner im Musik-Verzeichnis des Telefons und auf der Speicherkarte,
  Ordner → Titel, Antippen spielt ab dort der Reihe nach.
- „Listen von <App>“, falls der aktuelle Player welche anbietet.
- Ab 0.14.0: **SailWave: Sender** (aus SailWaves Datenbank) und **Sailcast:
  Podcasts** (Abos aus Sailcasts Datenbank, Folgen aus den Feeds) – gespielt vom
  eigenen Player. Ab 0.18.0 sucht SailAuto die Sailcast-Abos in allen Dateien
  der App (SQLite, JSON, OPML); im Log steht, woher sie kamen.
- Ab 0.18.0: **TuneBridge**: Listen wie auf TuneBridges Startseite (auf dem
  Telefon, Favoriten, zuletzt gehört, Playlists, Alben) und Suche in allen Songs,
  die TuneBridge kennt. Gelesen aus `~/.local/share/harbour-tunebridge/` (nur
  lesen). Ab 0.52.0 spielt nur noch TuneBridge selbst (siehe 0.52.0). Playlists erscheinen, sobald sie einmal in
  TuneBridge geöffnet wurden. Spielt TuneBridge gerade, stehen seine Listen
  oben.
- Ab 0.23.0: Hat TuneBridge die Auto-Erweiterung (`docs/tunebridge-carlink.md`,
  MPRIS `OpenUri` mit `tunebridge:`), spielt TuneBridge Listen und Suchtreffer
  selbst (auch Spotify-Songs), und die Suche geht online. Ab 0.52.0 Pflicht.
- Ab 0.18.0: App wechseln / beenden als kleine Icons oben in der Liste.

Adresssuche ohne OSM Scout Server: online über Photon (wie Pure Maps).

## Helles Aussehen (ab 0.20.0)

Einstellung „Anzeige im Auto → Aussehen“: Automatisch (hell am Tag, dunkel bei
Nacht nach dem Lichtsensor des Autos, Standard), Immer hell, Immer dunkel.
Die Karte hat eigene Tag- und Nachtfarben.

## GPU (ab 0.24.0)

Bildschirm und Karte werden über OpenGL gezeichnet (Framebuffer mit
Kantenglättung, Karte direkt auf der GPU, die Kartentextur bleibt dort). Die
ersten Bilder werden geprüft; stimmt etwas nicht oder fehlt OpenGL, zeichnet
SailAuto von selbst mit der CPU (Protokoll: „Grafik: …“). Ab 0.26.1 wird die
geneigte Karte im GPU-Modus als Textur mit Mipmaps und 16x anisotroper
Filterung gezeichnet (eigener Shader, perspektivisch korrekt; GLES 3 wenn
vorhanden): die Ferne flimmert nicht mehr. Protokoll: „Karte: GPU-Filter …“. Schalter in den
Einstellungen.

Video-Kodierer (ab 0.25.0): zuerst der Hardware-Kodierer des Telefons direkt
über libdroidmedia (per libhybris geladen, YUV-Bilder statt Kamera-Puffer; der
Aufbau der Android-Strukturen richtet sich nach der installierten
droidmedia-Version). Kommt nach 4 s kein Bild oder meldet er einen Fehler, geht
es mit Software weiter. Stürzt die App dabei ab, bleibt eine Markierung
(`~/.cache/harbour-sailauto/harbour-sailauto/hwenc-trying`) und beim nächsten
Start wird gleich Software genommen. Software: openh264 v2.7.0 (NEON,
Bildschirm-Modus, Keyframe alle ~10 s, QP 18–40, 3 Mbit/s bei 800×480).
Schalter „Hardware-Videokodierer“.

## Stromsparen (ab 0.18.1)

Ein Bild, das sich nicht ändert, wird nicht neu kodiert: ruhige Seiten laufen
mit 1 Bild/s statt 30, nach 1 s ohne Änderung wird nur 5-mal pro Sekunde
nachgesehen; Tippen bringt sofort volle Rate. Die Karte beim Fahren läuft mit
so vielen Bildern, wie das Auto nimmt (meist 30/s). `SAILAUTO_FULLFPS=1` schaltet das ab.

## Wetter, Ladebildschirm

Ab 0.12.0. **Wetter** oben im Auto (Symbol + Temperatur), antippen: jetzt,
nächste 6 Stunden, 3 Tage. Quelle Open-Meteo (kein Schlüssel); dafür geht die
auf ~10 km gerundete Position ins Internet. Schalter „Wetter im Auto“.
**Ladebildschirm** beim Start einer App aus dem Auto (bis ihr Player da ist,
max. 15 s; Antippen schließt). **Musik ohne Player:** freundlicher Hinweis und
Kacheln zum Starten der Musik-Apps.

## Autostart im Auto

Ab 0.5.0, Schalter „Autostart im Auto“ (Standard: aus). Schaltet den
Root-Dienst `harbour-sailauto-autostart` ein. Der startet SailAuto (USB-Modus
gleich an), wenn

- das Auto per USB Android Auto anfragt (Kernel-Meldung `ACCESSORY=START`, auch
  im normalen USB-Modus – ob der Sailfish-Kernel das im MTP-/Entwicklermodus
  meldet, zeigt der erste Test), oder
- sich das Telefon per Bluetooth mit einem bekannten Auto verbindet. Bekannt =
  einmal per USB verbunden; die App merkt sich die Bluetooth-Adresse des Autos
  (`~/.local/share/org.roterfux/harbour-sailauto/cars`).

Ist das Auto 60 s weg (USB nicht verbunden und kein Bluetooth), stellt der
Dienst USB wieder auf normal. Log: `/run/harbour-sailauto/autostart.log`,
Status: `devel-su sh /usr/share/harbour-sailauto/aoa-gadget.sh status`.

## Telefon-Ton im Auto

Ab 0.3.0, Schalter „Telefon-Ton ins Auto“ (Standard: an). Sobald das Auto-Bild
läuft, legt die App in PulseAudio einen virtuellen Ausgang „SailAuto-Auto“ an,
macht ihn zum Standard und leitet alle laufenden Wiedergaben dorthin um
(Musik-Apps, Pure Maps, …). Ab 0.4.1 schreibt PulseAudio den Ton in eine Pipe
(module-pipe-sink, keine Aufnahme → kein Mikrofon, keine Rückkopplung); Lücken
(Pause, Titelwechsel) füllt die App mit Stille. Der Ton geht (48 kHz Stereo)
über den Medienkanal ans Auto: sobald etwas spielt Audio-Fokus +
START, nach 3 s Stille STOP + Fokus zurück (Radio kommt wieder). Beim Trennen,
Beenden oder SIGTERM wird alles zurückgestellt; ein Überbleibsel nach einem
Absturz wird beim nächsten Start entfernt. Im Log: `Ton: "<App>" … spielt im
Auto`, oder `… wird vom System immer wieder zurückgeholt`, falls die
Sailfish-Audiorichtlinie die Umleitung verhindert.

Gesprächston und Mikrofon laufen beim Telefonieren über die Bluetooth-Freisprechanlage
des Autos, nicht über Android Auto.

## Musiksteuerung

Ab 0.4.0. Die App findet den Musik-Player am Telefon über MPRIS (Sailfish-
Mediaplayer und andere Player mit MPRIS-Unterstützung). Die Seite „Musik“ im
Auto zeigt Cover, Titel, Interpret, Album, Fortschritt und ⏮ ⏯ ⏭.
Lenkradtasten: die App bindet genau die Tasten, die das Auto anbietet
(Log: `Dienst …: Touch/Tasten Tasten: …`), und gibt PLAY_PAUSE/PLAY/PAUSE/
NEXT/PREVIOUS an den Player weiter. Ohne Player bleibt der Knopf der Tontest.
Spulen (ab 0.4.2): ⏭/⏮ am Lenkrad halten = 10 s-Schritte alle 0,5 s,
REWIND/FAST_FORWARD (89/90) genauso, Tippen auf den Fortschrittsbalken springt
an die Stelle (MPRIS Seek/SetPosition).

Kombiinstrument: Titel dort nur, wenn das Auto einen Musikstatus-Dienst
anbietet – der Touran (MIB2) tut das nicht.

## Tontest

Im Auto auf dem SailAuto-Bildschirm „Musik“ → Play: eine Test-Melodie über den
Medienkanal (48 kHz Stereo); erster Ton nur links, zweiter nur rechts, dann
beide. Pause stoppt. Am Telefon im Pull-down-Menü: „Tontest Musik“ und
„Tontest Ansage“ (3 Pieptöne auf dem Navigationsansage-Kanal, das Auto sollte
das Radio leiser machen). Ablauf wie bei Android: Audio-Fokus anfragen →
START → PCM in Echtzeit im ACK-Fenster des Autos → STOP → Fokus freigeben.
Im Log: `Audio-Fokus vom Auto: …`, `Tontest …`.

Unterbricht das Auto selbst (Verkehrsfunk, eigene Ansage, Radio-Taste), pausiert
SailAuto den Player; bei einer kurzen Unterbrechung behält SailAuto den
Audio-Fokus, und der Player läuft danach von allein weiter. Sagt das Auto nie
„zurück“, geht der Ton wieder ans Auto, sobald die Musik wieder spielt (oder nach
2 min); beim Neuverbinden startet der Ton immer frisch. Ändert sich die Lautstärke am Telefon, zeigt der Autobildschirm sie
2 s lang unten als Balken.

Am PC: `python3 tools/hu_sim.py --sound-test --audio-out snd` schreibt den
empfangenen Ton als `snd-ch<N>.wav`.

## Diagnose ohne Auto

Jede Sitzung (WLAN oder USB) wird aufgezeichnet in
`~/Documents/SailAuto/<Datum-Uhrzeit>/`:

| Datei | Inhalt |
|---|---|
| `log.txt` | alles lesbar: jede Nachricht beider Richtungen mit Namen und dekodiertem Inhalt, TLS-Details (Version, Cipher, Zertifikat des Autos), Fehler, „HÄNGT“-Warnungen nach 10 s ohne Fortschritt, Zusammenfassung am Ende |
| `trace.bin` | alle Nachrichten roh (ausgehendes Video gekürzt) |
| `discovery.bin` / `.txt` | was das Auto anbietet (Kanäle, Audio-Formate, Bluetooth, Hersteller) |

Am PC auswerten bzw. das Auto nachspielen:

```bash
python3 tools/aap_trace.py ~/Documents/SailAuto/<Sitzung>/trace.bin
```

```bash
python3 tools/hu_sim.py --discovery discovery.bin --seconds 10
```

Holen vom Telefon (WLAN, SSH an):

```bash
scp -r defaultuser@<telefon-ip>:Documents/SailAuto ./sailauto-logs
```

## Zertifikat

- Ohne Dateien: selbstsigniertes Dev-Zertifikat (OpenAuto prüft das Telefon nicht).
- Eigenes Zertifikat: `cert.pem` (Leaf + ggf. Kette dahinter) und `key.pem`
  nach `~/.local/share/org.roterfux/harbour-sailauto/` kopieren, neu verbinden.
  Status-Zeile zeigt dann „eigenes“.
- Ein echtes Auto prüft die Kette gegen Googles Android-Auto-CA. Das
  Zertifikat dafür kommt vom Nutzer; die App lädt es nur.

## RPM bauen

GitHub Actions (`.github/workflows/build.yml`) baut mit
`coderus/sailfishos-platform-sdk:5.2.0.15` für aarch64, armv7hl und i486 und
hängt die RPMs an ein Pre-Release `build-<sha>`. Lokal mit sfdk:

```bash
sfdk -c target=SailfishOS-5.2.0.15-aarch64 build
```

Nicht Harbour-tauglich (GStreamer/OpenSSL direkt gelinkt, offener Port) →
Verteilung über OpenRepos/Chum.

## Aufwand bis zum echten Einsatz

Stand: alles fertig bis auf 4b (kabellos). Die Zahlen sind die ursprüngliche Schätzung.

Schätzung in Claude-Sitzungen (je 1–3 h). Dazu kommt deine Testzeit am
Gerät – Claude sieht weder Telefon noch Auto, jede Runde braucht Logs/Screenshots von dir.

| Phase | Inhalt | Claude | Risiko |
|---|---|---|---|
| 0 ✅ | Erste Version: Protokoll, TLS, Video, Touch, Sensoren, Simulator | 1 | – |
| 1 ✅ | Am Telefon gegen OpenAuto zum Laufen bringen: droidvenc-Format/Latenz, Keyframes, KeepAlive, Bugs aus echten Logs | 1–2 | mittel (Encoder je Gerät anders) |
| 2 ✅ | Audio: Medien-/Sprach-/Systemkanal (PCM aus PulseAudio), Audio-Fokus. Anrufe samt Mikrofon laufen über die Bluetooth-Freisprechanlage | 2–3 | mittel |
| 3 ✅ | Echte Oberfläche (mit QPainter statt QML): MPRIS-Mediensteuerung, Anrufe (oFono/voicecall), Benachrichtigungen, Drehregler/Tasten | 3–5 | niedrig–mittel |
| 4a ✅ | Echtes Auto per USB: Telefon muss USB-Gadget im AOA-Modus werden (Accessory-Funktion im Kernel, usb-moded-Konfiguration, root) | 3–6 | **hoch**, geräteabhängig |
| 4b | Kabelloses Android Auto: Bluetooth-RFCOMM-Profil (BlueZ), WLAN-Daten tauschen, Telefon als TCP-Client zur HU | 3–5 | mittel–hoch |
| 5 ✅ | Navigation mit Karte (eigene Karte und Navigation, dazu Pure Maps/OSM Scout Server) | 3–6 | mittel |

Grob: **Erste Version gegen OpenAuto am Telefon ≈ 2–3 Sitzungen, „im eigenen Auto mit
Ton und Grundfunktionen“ ≈ 12–20 Sitzungen.** Größter Unsicherheitsfaktor ist
USB-AOA auf dem konkreten Sailfish-Gerät (Kernel-Support) bzw. ob das Auto
dein Zertifikat akzeptiert.

## Lizenz

GPLv3 (Protokollwissen aus aasdk/OpenAuto, beide GPLv3).

## Fremdcode / Lizenzen

- openh264 v2.7.0 (BSD-2-Clause), `third_party/openh264`
- Kachel-Symbole im Auto: Material Design Icons (Apache License 2.0)
- Karte: © OpenStreetMap-Mitwirkende (ODbL), © OpenMapTiles (Vektorschema); Vektorkacheln von OSM Scout Server oder OpenFreeMap, Bildkacheln von openstreetmap.org, Ortsnamen dort über Overpass; Routen: Valhalla (OSM Scout Server / FOSSGIS); Verkehrsmeldungen: TomTom (eigener Schlüssel)
