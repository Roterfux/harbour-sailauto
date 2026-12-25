import QtQuick 2.6
import Sailfish.Silica 1.0

Page {
    id: page
    allowedOrientations: Orientation.All
    property bool copied: false

    Timer {
        interval: 5000
        repeat: true
        triggeredOnStart: true
        running: Qt.application.active && page.visible
        onTriggered: outages.refresh()
    }

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height + Theme.paddingLarge

        PullDownMenu {
            MenuItem {
                text: qsTr("Protokoll löschen")
                enabled: outages.items.length > 0 && !outages.busy
                onClicked: remorse.execute(qsTr("Protokoll wird gelöscht"), function() { outages.clear() })
            }
            MenuItem {
                text: qsTr("Alle als Text kopieren")
                enabled: outages.items.length > 0
                onClicked: { Clipboard.text = outages.report(); page.copied = true }
            }
        }

        Column {
            id: column
            width: parent.width
            spacing: Theme.paddingMedium

            PageHeader { title: qsTr("Ausfall-Protokoll"); description: page.copied ? qsTr("In die Zwischenablage kopiert") : "" }

            TextSwitch {
                text: qsTr("Ausfälle protokollieren")
                description: qsTr("Läuft im Hintergrund weiter, auch wenn die App zu ist und nach einem Neustart des Telefons.")
                automaticCheck: false
                checked: outages.enabled
                busy: outages.busy
                onClicked: outages.setEnabled(!outages.enabled)
            }
            TextSwitch {
                text: qsTr("Mobilfunk bei Ausfall neu starten")
                description: qsTr("Wie ein kurzer Flugmodus, aber WLAN und Bluetooth bleiben an. Nach 3 Minuten ohne Netz, dann in immer größeren Abständen. Nie während eines Gesprächs.")
                automaticCheck: false
                enabled: outages.enabled
                checked: outages.autoReset
                onClicked: outages.autoReset = !outages.autoReset
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                visible: outages.problem.length > 0
                wrapMode: Text.Wrap
                color: app.levelColor(0)
                text: outages.problem
            }

            SectionHeader { text: qsTr("Ausfälle") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                visible: outages.items.length === 0
                wrapMode: Text.Wrap
                color: Theme.secondaryHighlightColor
                text: outages.enabled ? qsTr("Noch kein Ausfall. Lücken unter 20 Sekunden zählen nicht.") : qsTr("Das Protokoll ist aus.")
            }
            Repeater {
                model: outages.items
                Column {
                    x: Theme.horizontalPageMargin
                    width: column.width - 2 * x
                    bottomPadding: Theme.paddingMedium
                    Item {
                        width: parent.width
                        height: Math.max(title.height, time.height)
                        Label {
                            id: title
                            width: parent.width - time.width - Theme.paddingMedium
                            wrapMode: Text.Wrap
                            text: modelData.title
                        }
                        Label {
                            id: time
                            anchors.right: parent.right
                            color: modelData.open ? app.levelColor(0) : Theme.highlightColor
                            text: modelData.duration
                        }
                    }
                    Label {
                        width: parent.width
                        wrapMode: Text.Wrap
                        font.pixelSize: Theme.fontSizeSmall
                        color: Theme.highlightColor
                        text: modelData.verdict
                    }
                    Label {
                        width: parent.width
                        wrapMode: Text.Wrap
                        font.pixelSize: Theme.fontSizeExtraSmall
                        color: Theme.secondaryColor
                        text: modelData.details
                    }
                }
            }
        }
        VerticalScrollDecorator {}
    }
    RemorsePopup { id: remorse }
}
