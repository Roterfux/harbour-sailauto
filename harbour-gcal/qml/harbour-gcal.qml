import QtQuick 2.2
import Sailfish.Silica 1.0
import "pages"
import "js/Google.js" as Google

ApplicationWindow {
    id: app

    property var events: []
    property bool loading: false
    property string error: ""
    property var nextEvent: {
        var now = Date.now()
        for (var i = 0; i < events.length; ++i)
            if (!events[i].allDay && events[i].end > now) return events[i]
        return null
    }

    function reload() {
        if (!Google.signedIn()) { events = []; return }
        loading = true
        error = ""
        Google.loadAgenda(30, function (err, list) {
            loading = false
            if (err) error = err
            else events = list
        })
    }

    initialPage: Component { MainPage {} }
    cover: Qt.resolvedUrl("cover/CoverPage.qml")
    allowedOrientations: defaultAllowedOrientations
    Component.onCompleted: reload()
}
