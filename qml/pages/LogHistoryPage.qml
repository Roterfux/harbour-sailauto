import QtQuick 2.2
import Sailfish.Silica 1.0
import "../components"

// Logs of earlier app starts (kept in ~/Documents/SailAuto/Protokolle, newest 30)
Page {
    allowedOrientations: Orientation.All
    property var files: controller.logFiles()

    SilicaListView {
        anchors.fill: parent
        model: files
        header: IconHeader { title: qsTr("Frühere Protokolle"); icon: "history" }

        delegate: ListItem {
            contentHeight: Theme.itemSizeSmall
            onClicked: pageStack.animatorPush(Qt.resolvedUrl("LogFilePage.qml"), { path: modelData.path, title: modelData.label })
            Label {
                x: Theme.horizontalPageMargin
                anchors.verticalCenter: parent.verticalCenter
                text: modelData.label + (modelData.current ? qsTr(" (jetzt)") : "")
                color: highlighted ? Theme.highlightColor : Theme.primaryColor
            }
            Label {
                anchors { right: parent.right; rightMargin: Theme.horizontalPageMargin; verticalCenter: parent.verticalCenter }
                text: modelData.size
                color: Theme.secondaryColor
                font.pixelSize: Theme.fontSizeSmall
            }
        }
        ViewPlaceholder {
            enabled: files.length === 0
            text: qsTr("Noch keine Protokolle")
        }
        VerticalScrollDecorator {}
    }
}
