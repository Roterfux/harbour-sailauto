import QtQuick 2.2
import Sailfish.Silica 1.0
import Nemo.KeepAlive 1.2
import "../components"

Page {
    id: page
    allowedOrientations: Orientation.All
    readonly property var now: meter.now
    readonly property var link: meter.link
    readonly property bool busy: meter.measuring || meter.speedRunning
    readonly property bool online: now.network === true

    // The phone would sleep in the middle of a measurement
    DisplayBlanking { preventBlanking: page.busy }

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height + Theme.paddingLarge

        PullDownMenu {
            MenuItem {
                text: qsTr("Was bedeuten die Werte?")
                onClicked: pageStack.push(Qt.resolvedUrl("HelpPage.qml"))
            }
            MenuItem {
                text: qsTr("Messungen vergleichen")
                enabled: meter.runs.length > 0
                onClicked: pageStack.push(Qt.resolvedUrl("RunsPage.qml"))
            }
        }

        Column {
            id: column
            width: parent.width
            spacing: Theme.paddingMedium

            PageHeader {
                title: qsTr("Netzmesser")
                description: page.online ? (now.operator || "") + (now.roaming ? " · Roaming" : "") : ""
            }

            ComboBox {
                visible: meter.sims.length > 1
                enabled: !page.busy
                label: qsTr("Karte")
                currentIndex: meter.sim
                menu: ContextMenu {
                    Repeater {
                        model: meter.sims
                        MenuItem { text: modelData; onClicked: meter.sim = index }
                    }
                }
            }

            Label {
                visible: meter.problem.length > 0
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                wrapMode: Text.Wrap
                color: Theme.highlightColor
                text: meter.problem
            }

            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                horizontalAlignment: Text.AlignHCenter
                font.pixelSize: Theme.fontSizeHuge * 1.6
                color: app.levelColor(page.online ? now.strength : -1)
                text: page.online && now.dbm !== undefined ? now.dbm + " dBm" : "–"
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: Theme.highlightColor
                text: now.verdict || ""
            }

            SignalChart {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                values: meter.history
            }

            Column {
                width: parent.width
                visible: page.online
                DetailItem { label: qsTr("Netz"); value: now.tech + (now.band ? " · " + now.band : "") }
                DetailItem { label: qsTr("Signalstärke"); value: now.strengthText || "" }
                DetailItem {
                    label: qsTr("Signalqualität")
                    visible: now.quality >= 0
                    value: {
                        var v = now.qualityText || ""
                        if (now.snr !== undefined) v += " · SNR " + app.number(now.snr, 1) + " dB"
                        if (now.rsrq !== undefined) v += " · RSRQ " + now.rsrq + " dB"
                        return v
                    }
                }
                DetailItem { label: qsTr("Anzeige von Sailfish"); visible: now.percent !== undefined; value: now.percent + " %" }
                DetailItem { label: qsTr("Netzmodus"); visible: !!now.preference; value: now.preference || "" }
            }

            SectionHeader { text: qsTr("WLAN und Internet") }
            Column {
                width: parent.width
                DetailItem {
                    label: qsTr("WLAN")
                    value: !link.wifi ? qsTr("nicht verbunden")
                         : link.wifiName + (link.wifiBand ? " · " + link.wifiBand : "")
                }
                DetailItem {
                    label: qsTr("WLAN-Signal")
                    visible: link.wifiDbm !== undefined
                    value: link.wifiDbm + " dBm · " + link.wifiText
                }
                DetailItem {
                    label: qsTr("Internet läuft über")
                    value: !link.via ? qsTr("keine Verbindung")
                         : link.viaText + (link.online ? "" : qsTr(" (Internet nicht bestätigt)"))
                }
            }

            SectionHeader { text: qsTr("Messung (1 Minute)") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.secondaryHighlightColor
                text: link.via === "wifi" ? qsTr("Misst den Empfang und prüft das Internet über WLAN. Für den Mobilfunk vorher das WLAN ausschalten.")
                    : link.via === "cellular" ? qsTr("Misst den Empfang und prüft das Internet über Mobilfunk. Für das WLAN vorher damit verbinden.")
                    : qsTr("Misst den Empfang und prüft die Internetverbindung.")
            }

            TextField {
                id: nameField
                width: parent.width
                enabled: !page.busy
                label: qsTr("Name der Messung")
                placeholderText: qsTr("z. B. Küche, 4G")
                EnterKey.iconSource: "image://theme/icon-m-enter-close"
                EnterKey.onClicked: focus = false
            }
            ProgressBar {
                width: parent.width
                visible: meter.measuring
                value: meter.progress
                label: qsTr("Telefon ruhig liegen lassen")
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                enabled: !meter.speedRunning
                text: meter.measuring ? qsTr("Abbrechen") : qsTr("Messung starten")
                onClicked: {
                    nameField.focus = false
                    if (meter.measuring) meter.cancelRun(); else meter.startRun(nameField.text)
                }
            }

            SectionHeader { text: qsTr("Tempo") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.secondaryHighlightColor
                text: qsTr("Dauert höchstens 10 Sekunden. Verbraucht beim Download bis zu %1 MB, beim Upload bis zu %2 MB").arg(meter.downloadLimitMb).arg(meter.uploadLimitMb)
                    + (link.via === "wifi" ? qsTr(" über WLAN.")
                       : link.via === "cellular" ? qsTr(" vom mobilen Datenvolumen.") + (now.roaming ? qsTr(" Achtung: Roaming!") : "")
                       : ".")
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                visible: meter.speedRunning
                horizontalAlignment: Text.AlignHCenter
                font.pixelSize: Theme.fontSizeHuge
                color: Theme.highlightColor
                text: (meter.speedUpload ? "↑ " : "↓ ") + app.number(meter.speedMbit, 1) + " Mbit/s"
            }
            ProgressBar {
                width: parent.width
                visible: meter.speedRunning
                value: meter.speedProgress
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                visible: meter.speedProblem.length > 0 && !meter.speedRunning
                wrapMode: Text.Wrap
                color: app.levelColor(0)
                text: meter.speedProblem
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: meter.speedRunning
                text: qsTr("Abbrechen")
                onClicked: meter.cancelSpeed()
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: !meter.speedRunning
                enabled: !meter.measuring
                text: qsTr("Download messen")
                onClicked: { nameField.focus = false; meter.startSpeed(nameField.text, false) }
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                visible: !meter.speedRunning
                enabled: !meter.measuring
                text: qsTr("Upload messen")
                onClicked: { nameField.focus = false; meter.startSpeed(nameField.text, true) }
            }

            Column {
                id: last
                readonly property var run: meter.runs.length > 0 ? meter.runs[0] : ({})
                width: parent.width
                visible: meter.runs.length > 0 && !page.busy
                SectionHeader { text: qsTr("Letzte Messung") }
                RunItem { run: last.run; onClicked: pageStack.push(Qt.resolvedUrl("RunsPage.qml")) }
            }

            SectionHeader { text: qsTr("Ausfall-Protokoll") }
            Label {
                readonly property var newest: outages.items.length > 0 ? outages.items[0] : ({})
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeSmall
                color: newest.open ? app.levelColor(0) : Theme.secondaryHighlightColor
                text: newest.open ? qsTr("Netz weg seit %1").arg(newest.duration)
                    : newest.title ? qsTr("Letzter Ausfall: %1, %2").arg(newest.title).arg(newest.duration)
                    : outages.enabled ? qsTr("Läuft. Noch kein Ausfall.")
                    : qsTr("Hält im Hintergrund fest, wann das Netz verschwindet und was es zurückbringt.")
            }
            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Protokoll öffnen")
                onClicked: pageStack.push(Qt.resolvedUrl("OutagesPage.qml"))
            }

            Column {
                width: parent.width
                visible: meter.neighbours.length > 0
                SectionHeader { text: qsTr("Weitere Funkzellen in Reichweite") }
                Repeater {
                    model: meter.neighbours
                    DetailItem {
                        label: modelData.tech + (modelData.band ? " · " + modelData.band : "")
                        value: modelData.dbm + " dBm" + (modelData.registered ? qsTr(" (mitbenutzt)") : "")
                    }
                }
            }
        }
        VerticalScrollDecorator {}
    }
}
