import QtQuick 2.2
import Sailfish.Silica 1.0

// TextSwitch with an icon on the right (image://mdi/<icon>)
Item {
    id: root
    property alias text: sw.text
    property alias description: sw.description
    property alias checked: sw.checked
    property alias automaticCheck: sw.automaticCheck
    property string icon
    signal clicked()

    width: parent ? parent.width : Screen.width
    height: sw.height

    TextSwitch {
        id: sw
        width: parent.width - Theme.iconSizeSmallPlus - Theme.horizontalPageMargin
        onClicked: root.clicked()
    }
    HighlightImage {
        anchors {
            right: parent.right; rightMargin: Theme.horizontalPageMargin
            top: parent.top; topMargin: Theme.paddingLarge
        }
        width: Theme.iconSizeSmallPlus
        height: width
        sourceSize.width: width
        sourceSize.height: height
        source: root.icon !== "" ? "image://mdi/" + root.icon : ""
        color: sw.checked ? Theme.highlightColor : Theme.secondaryColor
        highlightColor: Theme.highlightColor
        highlighted: sw.highlighted
    }
}
