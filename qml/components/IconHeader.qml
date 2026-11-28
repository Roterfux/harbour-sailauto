import QtQuick 2.2
import Sailfish.Silica 1.0

// PageHeader with the page's icon on the left
Item {
    id: root
    property alias title: hdr.title
    property alias description: hdr.description
    property string icon

    width: parent ? parent.width : Screen.width
    height: hdr.height

    PageHeader { id: hdr }
    HighlightImage {
        x: Theme.horizontalPageMargin
        anchors.verticalCenter: hdr.verticalCenter
        width: Theme.iconSizeMedium
        height: width
        sourceSize.width: width
        sourceSize.height: height
        source: root.icon !== "" ? "image://mdi/" + root.icon : ""
        color: Theme.highlightColor
    }
}
