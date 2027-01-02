import QtQuick 2.2
import Sailfish.Silica 1.0

Page {
    allowedOrientations: Orientation.All
    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height + Theme.paddingLarge
        Column {
            id: column
            width: parent.width
            spacing: Theme.paddingMedium
            PageHeader { title: qsTr("Was bedeuten die Werte?") }
            Repeater {
                model: [
                    [qsTr("Signalstärke (dBm)"), qsTr("Je näher an null, desto besser. Bei 4G: ab −85 sehr gut, ab −95 gut, ab −105 mittel, ab −115 schwach. 10 dB Unterschied bedeuten zehnmal so viel Leistung.")],
                    [qsTr("Signalqualität (SNR, RSRQ)"), qsTr("Wie sauber das Signal ist. Schlechte Werte bei starkem Signal bedeuten Störungen oder eine ausgelastete Zelle.")],
                    [qsTr("Anzeige von Sailfish"), qsTr("Sailfish nimmt den schlechtesten von mehreren Werten. Wenige Balken heißen deshalb nicht immer, dass das Signal schwach ist.")],
                    [qsTr("Band"), qsTr("700, 800 und 900 MHz reichen weit und kommen gut durch Wände. 1800 MHz und mehr sind schneller, reichen aber weniger weit.")],
                    [qsTr("Richtig vergleichen"), qsTr("Immer an derselben Stelle und mehrmals messen, das Telefon dabei liegen lassen. Unterschiede unter 5 dB sind normal. 2G und 3G werden anders gemessen als 4G und 5G, ihre dBm-Werte lassen sich nicht direkt vergleichen.")],
                    [qsTr("4G und 5G vergleichen"), qsTr("Den Netzmodus in den Einstellungen unter „Mobilfunknetz“ umstellen, kurz warten und erneut messen. Diese App ändert den Netzmodus nicht.")],
                    [qsTr("WLAN-Signal"), qsTr("Ab −55 dBm sehr gut, ab −67 gut, ab −75 mittel, ab −82 schwach. 5 GHz ist schneller, 2,4 GHz reicht weiter. Mit den dBm-Werten des Mobilfunks nicht vergleichbar.")],
                    [qsTr("Internetprüfung"), qsTr("Während einer Messung baut die App alle 5 Sekunden kurz eine Verbindung zu one.one.one.one (Cloudflare) auf und misst die Antwortzeit. Cloudflare sieht dabei wie jede Webseite deine IP-Adresse. Inhalte werden nicht übertragen. Unter 50 ms ist gut, über 150 ms spürbar langsam.")],
                    [qsTr("Tempo"), qsTr("Nur auf Knopfdruck: Die App tauscht sinnlose Testdaten mit speed.cloudflare.com aus, höchstens 10 Sekunden lang. Download höchstens 30 MB, über WLAN 100 MB. Upload höchstens 15 MB, über WLAN 50 MB. Bei schwachem Netz ist es weniger.\n\nDownload: Ab 5 Mbit/s läuft ein HD-Video, ab 1 Mbit/s Musik und Karten. Upload: Ab 3 Mbit/s geht ein Videoanruf. Upload ist im Mobilfunk meist deutlich langsamer und leidet bei schwachem Signal zuerst, weil das Telefon schwächer sendet als der Mast.")],
                    [qsTr("Ausfall-Protokoll"), qsTr("Ein kleiner Dienst wartet im Hintergrund auf Meldungen des Mobilfunks und schreibt jeden Ausfall ab 20 Sekunden auf: die letzte Funkzelle, was zwischendurch geschah und was das Netz zurückbrachte. Die Zellen bekommen Kürzel, die nur auf diesem Telefon gelten und keinen Ort verraten.\n\nKommt das Netz öfter erst nach Flugmodus oder Neustart zurück, obwohl Funkzellen in Reichweite waren, hängt wahrscheinlich das Modem oder sein Treiber. Kommt es von selbst zurück und war keine Funkzelle zu sehen, war es ein Funkloch.")],
                    [qsTr("Mobilfunk neu starten"), qsTr("Schaltet bei einem Ausfall nur den Mobilfunk kurz aus und wieder ein, nach 3 Minuten, dann nach weiteren 12 und 45 Minuten, danach alle 2 Stunden. In einem Funkloch bringt das nichts und kostet etwas Akku. Während des Neustarts, einige Sekunden lang, ist auch kein Notruf möglich. Während eines Gesprächs passiert nichts.")],
                    [qsTr("WLAN und Mobilfunk vergleichen"), qsTr("Das Telefon nutzt immer nur einen Weg ins Internet, bei verbundenem WLAN das WLAN. Deshalb zweimal messen: einmal mit WLAN, einmal mit ausgeschaltetem WLAN und eingeschalteten mobilen Daten.")]
                ]
                Column {
                    width: column.width
                    SectionHeader { text: modelData[0] }
                    Label {
                        x: Theme.horizontalPageMargin
                        width: parent.width - 2 * x
                        wrapMode: Text.Wrap
                        text: modelData[1]
                    }
                }
            }
        }
        VerticalScrollDecorator {}
    }
}
