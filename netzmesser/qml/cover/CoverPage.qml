import QtQuick 2.2
import Sailfish.Silica 1.0

CoverBackground {
    id: cover
    onStatusChanged: app.coverVisible = status === Cover.Active

    Column {
        anchors.centerIn: parent
        width: parent.width - 2 * Theme.paddingMedium
        Label {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            font.pixelSize: Theme.fontSizeHuge
            color: app.levelColor(meter.now.strength)
            text: meter.now.network && meter.now.dbm !== undefined ? meter.now.dbm : "–"
        }
        Label {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            font.pixelSize: Theme.fontSizeSmall
            text: "dBm"
        }
        Label {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fontSizeSmall
            color: Theme.secondaryColor
            text: meter.measuring ? qsTr("Messung läuft: %1 %").arg(Math.round(meter.progress * 100))
                : meter.speedRunning ? (meter.speedUpload ? "↑ " : "↓ ") + app.number(meter.speedMbit, 1) + " Mbit/s"
                : meter.now.network ? meter.now.tech + " " + (meter.now.band || "") : qsTr("Kein Netz")
        }
    }
}
