import QtQuick 2.2
import Sailfish.Silica 1.0

// SectionHeader with a small icon after the text
Item {
    id: root
    property alias text: hdr.text
    property string icon

    width: parent ? parent.width : Screen.width
    height: hdr.height

    SectionHeader {
        id: hdr
        width: parent.width - 2 * Theme.horizontalPageMargin - img.width - Theme.paddingMedium
    }
    HighlightImage {
        id: img
        anchors {
            right: parent.right; rightMargin: Theme.horizontalPageMargin
            verticalCenter: hdr.verticalCenter
        }
        width: Theme.iconSizeExtraSmall
        height: width
        sourceSize.width: width
        sourceSize.height: height
        source: root.icon !== "" ? "image://mdi/" + root.icon : ""
        color: Theme.highlightColor
    }
}
