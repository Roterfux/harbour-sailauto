import QtQuick 2.2
import Sailfish.Silica 1.0

ListItem {
    id: item
    property var run: ({})
    contentHeight: texts.height + 2 * Theme.paddingMedium

    Label {
        id: value
        anchors { right: parent.right; rightMargin: Theme.horizontalPageMargin; top: texts.top }
        font.pixelSize: Theme.fontSizeLarge
        color: app.levelColor(item.run.strength)
        text: item.run.mbit !== undefined ? (item.run.upload ? "↑ " : "↓ ") + app.number(item.run.mbit, 1) + " Mbit/s"
            : item.run.dbm !== undefined ? app.number(item.run.dbm, 0) + " dBm" : qsTr("kein Netz")
    }
    Column {
        id: texts
        y: Theme.paddingMedium
        anchors { left: parent.left; right: value.left; leftMargin: Theme.horizontalPageMargin; rightMargin: Theme.paddingMedium }
        Label {
            width: parent.width
            truncationMode: TruncationMode.Fade
            textFormat: Text.PlainText
            text: item.run.name || ""
        }
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fontSizeExtraSmall
            color: Theme.secondaryColor
            text: {
                var r = item.run, l = [r.time]
                if (r.tech) l.push(r.tech + (r.band ? " " + r.band : ""))
                if (r.mbit !== undefined) l.push((r.upload ? qsTr("Upload, %1 MB") : qsTr("Download, %1 MB")).arg(app.number(r.megabytes, 1)))
                if (r.mbit !== undefined && r.dbm !== undefined) l.push(r.dbm + " dBm")
                if (r.min !== undefined) l.push(r.min + qsTr(" bis ") + r.max + " dBm")
                if (r.snr !== undefined) l.push("SNR " + app.number(r.snr, 1) + " dB")
                if (r.percent !== undefined) l.push("Sailfish " + app.number(r.percent, 0) + " %")
                if (r.shares) l.push(r.shares)
                if (r.changes > 0) l.push(qsTr("%1× Zelle gewechselt").arg(r.changes))
                if (r.gaps > 0) l.push(qsTr("%1 von %2 Werten ohne Netz").arg(r.gaps).arg(r.samples))
                if (r.preference) l.push(qsTr("Netzmodus ") + r.preference)
                return l.join(" · ")
            }
        }
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fontSizeExtraSmall
            color: Theme.highlightColor
            text: item.run.verdict || ""
        }
        Label {
            width: parent.width
            visible: text.length > 0
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fontSizeExtraSmall
            color: Theme.secondaryColor
            text: {
                var r = item.run, l = []
                if (r.wifiDbm !== undefined) l.push("WLAN " + app.number(r.wifiDbm, 0) + " dBm (" + r.wifiText + ")" + (r.wifiBand ? " " + r.wifiBand : ""))
                if (r.via) l.push(qsTr("Internet über ") + r.via)
                if (r.ping !== undefined) l.push(qsTr("Antwortzeit %1 ms, höchstens %2 ms").arg(r.ping).arg(r.pingMax))
                if (r.lost > 0) l.push(qsTr("%1 von %2 Versuchen fehlgeschlagen").arg(r.lost).arg(r.tried))
                if (r.viaChanged) l.push(qsTr("Weg während der Messung gewechselt"))
                return l.join(" · ")
            }
        }
        Label {
            width: parent.width
            visible: text.length > 0
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fontSizeExtraSmall
            color: app.levelColor(item.run.internetLevel)
            text: item.run.internetText || ""
        }
    }
}
