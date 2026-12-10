import QtQuick 2.2
import Sailfish.Silica 1.0

Page {
    property var ev
    allowedOrientations: Orientation.All

    function range() {
        var s = new Date(ev.start), e = new Date(ev.end)
        if (ev.allDay) return Qt.formatDate(s, "dddd, d MMMM yyyy")
        return Qt.formatDate(s, "dddd, d MMMM") + "\n" +
               Qt.formatTime(s, "hh:mm") + " – " + Qt.formatTime(e, "hh:mm")
    }

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: col.height + Theme.paddingLarge

        PullDownMenu {
            visible: ev.link !== ""
            MenuItem { text: qsTr("Open in browser"); onClicked: Qt.openUrlExternally(ev.link) }
        }

        Column {
            id: col
            width: parent.width
            PageHeader { title: ev.title; wrapMode: Text.Wrap }
            DetailItem { label: qsTr("When"); value: range() }
            DetailItem { label: qsTr("Where"); value: ev.location; visible: ev.location !== "" }
            DetailItem { label: qsTr("Calendar"); value: ev.calendar }
            Label {
                visible: ev.description !== ""
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                topPadding: Theme.paddingLarge
                text: ev.description.replace(/<[^>]*>/g, " ")
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.highlightColor
            }
        }
        VerticalScrollDecorator {}
    }
}
