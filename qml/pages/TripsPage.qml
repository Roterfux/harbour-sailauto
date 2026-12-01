import QtQuick 2.2
import Sailfish.Silica 1.0
import "../components"

// Trip log: one entry per drive (car connected -> disconnected)
Page {
    id: page
    allowedOrientations: Orientation.All

    property var trips: controller.trips()
    property string exported: ""

    function sumKm(days) {
        var s = 0
        for (var i = 0; i < trips.length; ++i)
            if (trips[i].daysAgo < days) s += trips[i].km
        return s.toFixed(0)
    }

    Connections {
        target: controller
        onTripsChanged: page.trips = controller.trips()
    }

    RemorsePopup { id: remorse }

    SilicaListView {
        anchors.fill: parent
        model: page.trips

        PullDownMenu {
            MenuItem {
                text: qsTr("Alle Fahrten löschen")
                visible: page.trips.length > 0
                onClicked: remorse.execute(qsTr("Fahrten löschen"), function() { controller.clearTrips() })
            }
            MenuItem {
                text: qsTr("Als CSV speichern")
                visible: page.trips.length > 0
                onClicked: page.exported = controller.exportTrips()
            }
        }

        header: Column {
            width: parent.width
            spacing: Theme.paddingSmall
            IconHeader { title: qsTr("Fahrten"); icon: "history" }
            IconSwitch {
                icon: "car"
                text: qsTr("Fahrten aufzeichnen")
                description: qsTr("Jede Verbindung mit dem Auto ist eine Fahrt: Zeit, Strecke (Radtempo des Autos, sonst GPS), "
                                  + "Höchsttempo. Bleibt nur am Telefon. Start und Ziel werden danach zu Straße und Ort "
                                  + "(dafür gehen diese zwei Punkte an den Ortsdienst Photon, wie bei der Zielsuche).")
                checked: controller.setting("trips/enabled", true)
                onCheckedChanged: controller.setSetting("trips/enabled", checked)
            }
            IconSwitch {
                icon: "history"
                text: qsTr("Fahrt-Rückblick im Auto")
                description: qsTr("Am Ziel (eigene Navigation) oder beim Einlegen von P: Strecke, Zeit, Verbrauch, Kosten und "
                                  + "Effizienz der Fahrt als Karte im Auto (antippen schließt).")
                checked: controller.setting("trips/summary", true)
                onCheckedChanged: controller.setSetting("trips/summary", checked)
            }
            DetailItem {
                visible: page.trips.length > 0
                label: qsTr("Letzte 7 / 30 Tage")
                value: page.sumKm(7) + " km / " + page.sumKm(30) + " km"
            }
            Label {
                visible: page.exported !== ""
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.highlightColor
                font.pixelSize: Theme.fontSizeExtraSmall
                text: qsTr("Gespeichert: %1").arg(page.exported)
            }
            Item { width: 1; height: Theme.paddingMedium }
        }

        delegate: ListItem {
            contentHeight: col.height + 2 * Theme.paddingMedium
            Column {
                id: col
                x: Theme.horizontalPageMargin
                y: Theme.paddingMedium
                width: parent.width - 2 * Theme.horizontalPageMargin
                Label {
                    width: parent.width
                    text: modelData.when
                    color: Theme.highlightColor
                    font.pixelSize: Theme.fontSizeSmall
                }
                Label {
                    width: parent.width
                    text: modelData.route
                    wrapMode: Text.Wrap
                }
                Label {
                    width: parent.width
                    text: modelData.facts
                    color: Theme.secondaryColor
                    font.pixelSize: Theme.fontSizeExtraSmall
                }
            }
        }

        ViewPlaceholder {
            enabled: page.trips.length === 0
            text: qsTr("Noch keine Fahrten")
            hintText: qsTr("Die nächste Fahrt mit SailAuto im Auto erscheint hier.")
        }
        VerticalScrollDecorator {}
    }
}
