import QtQuick 2.2
import Sailfish.Silica 1.0
import "../components"

Page {
    id: page
    allowedOrientations: Orientation.All
    property string path
    property string title
    property var lines: controller.readLogFile(path)

    SilicaListView {
        id: list
        anchors.fill: parent
        model: lines
        header: IconHeader { title: page.title; icon: "text" }

        PullDownMenu {
            MenuItem {
                text: qsTr("In Zwischenablage kopieren")
                onClicked: Clipboard.text = lines.join("\n")
            }
            MenuItem {
                text: qsTr("Dateipfad kopieren")
                onClicked: Clipboard.text = path
            }
        }
        delegate: Label {
            x: Theme.horizontalPageMargin
            width: list.width - 2 * Theme.horizontalPageMargin
            text: modelData
            wrapMode: Text.Wrap
            font.pixelSize: Theme.fontSizeExtraSmall
            font.family: "monospace"
        }
        VerticalScrollDecorator {}
    }
}
