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
                    [qsTr("4G und 5G vergleichen"), qsTr("Den Netzmodus in den Einstellungen unter „Mobilfunknetz“ umstellen, kurz warten und erneut messen. Diese App ändert keine Einstellung.")]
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
