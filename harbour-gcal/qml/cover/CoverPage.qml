import QtQuick 2.2
import Sailfish.Silica 1.0

CoverBackground {
    Column {
        anchors { left: parent.left; right: parent.right; margins: Theme.paddingLarge; verticalCenter: parent.verticalCenter }
        spacing: Theme.paddingSmall
        Label {
            width: parent.width
            font.pixelSize: Theme.fontSizeExtraSmall
            color: Theme.secondaryColor
            text: app.nextEvent ? Qt.formatDateTime(new Date(app.nextEvent.start), "ddd hh:mm") : ""
        }
        Label {
            width: parent.width
            wrapMode: Text.Wrap
            maximumLineCount: 4
            elide: Text.ElideRight
            text: app.nextEvent ? app.nextEvent.title : qsTr("No upcoming events")
        }
    }
    CoverActionList {
        CoverAction { iconSource: "image://theme/icon-cover-refresh"; onTriggered: app.reload() }
    }
}
