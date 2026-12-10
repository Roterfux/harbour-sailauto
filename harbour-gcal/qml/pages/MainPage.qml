import QtQuick 2.2
import Sailfish.Silica 1.0
import "../js/Google.js" as Google

Page {
    id: page
    allowedOrientations: Orientation.All

    function dayLabel(t) {
        var today = Google.dayStart(Date.now())
        var diff = Math.round((t - today) / 86400000)
        if (diff === 0) return qsTr("Today")
        if (diff === 1) return qsTr("Tomorrow")
        return Qt.formatDate(new Date(t), "dddd, d MMMM")
    }

    function timeLabel(e) {
        if (e.allDay) return qsTr("All day")
        return Qt.formatTime(new Date(e.start), "hh:mm") + " – " + Qt.formatTime(new Date(e.end), "hh:mm")
    }

    ListModel { id: model }

    function fill() {
        model.clear()
        for (var i = 0; i < app.events.length; ++i) {
            var e = app.events[i]
            model.append({ idx: i, title: e.title, when: timeLabel(e), where: e.location,
                           calendar: e.calendar, color: e.color, day: dayLabel(e.day) })
        }
    }
    Connections { target: app; onEventsChanged: page.fill() }
    Component.onCompleted: fill()

    SilicaListView {
        id: list
        anchors.fill: parent
        model: model
        header: PageHeader { title: qsTr("Agenda") }

        PullDownMenu {
            busy: app.loading
            MenuItem {
                text: qsTr("Account")
                onClicked: pageStack.animatorPush(Qt.resolvedUrl("AccountPage.qml"))
            }
            MenuItem { text: qsTr("Refresh"); onClicked: app.reload() }
        }

        section.property: "day"
        section.delegate: SectionHeader { text: section }

        delegate: ListItem {
            id: item
            contentHeight: Math.max(Theme.itemSizeMedium, col.height + 2 * Theme.paddingSmall)
            onClicked: pageStack.animatorPush(Qt.resolvedUrl("EventPage.qml"), { ev: app.events[idx] })

            Rectangle {
                id: bar
                x: Theme.horizontalPageMargin
                y: Theme.paddingSmall
                width: Theme.paddingSmall
                height: parent.height - 2 * Theme.paddingSmall
                radius: width / 2
                color: model.color
            }
            Column {
                id: col
                anchors {
                    left: bar.right; leftMargin: Theme.paddingMedium
                    right: parent.right; rightMargin: Theme.horizontalPageMargin
                    verticalCenter: parent.verticalCenter
                }
                Label {
                    width: parent.width
                    text: model.title
                    truncationMode: TruncationMode.Fade
                    color: item.highlighted ? Theme.highlightColor : Theme.primaryColor
                }
                Label {
                    width: parent.width
                    text: model.when + (model.where ? "  ·  " + model.where : "")
                    font.pixelSize: Theme.fontSizeExtraSmall
                    truncationMode: TruncationMode.Fade
                    color: item.highlighted ? Theme.secondaryHighlightColor : Theme.secondaryColor
                }
            }
        }

        ViewPlaceholder {
            enabled: list.count === 0 && !app.loading
            text: !Google.signedIn() ? qsTr("Not signed in")
                  : app.error !== "" ? qsTr("Could not load events")
                  : qsTr("No upcoming events")
            hintText: !Google.signedIn() ? qsTr("Pull down and open Account")
                      : app.error !== "" ? app.error : qsTr("Pull down to refresh")
        }
        BusyIndicator {
            anchors.centerIn: parent
            size: BusyIndicatorSize.Large
            running: app.loading && list.count === 0
        }
        VerticalScrollDecorator {}
    }
}
