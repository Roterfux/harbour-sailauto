import QtQuick 2.2
import Sailfish.Silica 1.0
import "../components"

Page {
    allowedOrientations: Orientation.All

    SilicaListView {
        id: list
        anchors.fill: parent
        model: meter.runs
        header: PageHeader { title: qsTr("Messungen"); description: copied ? qsTr("In die Zwischenablage kopiert") : "" }

        PullDownMenu {
            MenuItem {
                text: qsTr("Alle als Text kopieren")
                enabled: list.count > 0
                onClicked: { Clipboard.text = meter.report(); copied = true }
            }
        }
        delegate: RunItem {
            id: item
            run: modelData
            menu: ContextMenu {
                MenuItem { text: qsTr("Löschen"); onClicked: meter.removeRun(index) }
            }
        }
        ViewPlaceholder { enabled: list.count === 0; text: qsTr("Noch keine Messung") }
        VerticalScrollDecorator {}
    }
    property bool copied: false
}
