import QtQuick 2.2
import Sailfish.Silica 1.0
import "pages"

ApplicationWindow {
    id: app
    initialPage: Component { MainPage {} }
    cover: Qt.resolvedUrl("cover/CoverPage.qml")
    allowedOrientations: defaultAllowedOrientations

    property bool coverVisible: false

    function levelColor(level) {
        return level >= 3 ? "#5ed6a0" : level === 2 ? "#f0c550" : level >= 0 ? "#f07860" : Theme.secondaryColor
    }
    function number(v, decimals) { return Number(v).toLocaleString(Qt.locale(), "f", decimals) }

    // Asks the modem only while somebody looks (a running measurement goes on)
    readonly property bool wanted: Qt.application.active || coverVisible || meter.measuring || meter.speedRunning
    onWantedChanged: { meter.active = wanted; if (wanted) outages.refresh() }
    Component.onCompleted: meter.active = true
}
