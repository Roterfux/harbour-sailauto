import QtQuick 2.2
import Sailfish.Silica 1.0
import "../components"

// Statistics: consumption per trip, tank / temperature over time, the car's
// Info page and every value the car sends (VW ExLAP)
Page {
    id: page
    allowedOrientations: Orientation.All

    property int days: 30
    property var trips: []
    property var samples: []
    property var info: []
    property var values: []

    function reload() {
        var t = controller.trips().slice(0, 30).reverse() // oldest first
        var c = [], cl = [], tt = [], tl = [], km = [], kl = []
        for (var i = 0; i < t.length; ++i) {
            if (t[i].cons > 0) { c.push(t[i].cons); cl.push(t[i].date) }
            if (t[i].tempC > -999) { tt.push(t[i].tempC); tl.push(t[i].date) }
            km.push(t[i].km); kl.push(t[i].date)
        }
        consChart.values = c; consChart.labels = cl
        kmChart.values = km; kmChart.labels = kl
        var s = controller.carSamples(page.days)
        var tank = [], tankT = [], temp = [], tempT = [], cons = [], consT = []
        for (var j = 0; j < s.length; ++j) {
            if (s[j].tank !== undefined) { tank.push(s[j].tank); tankT.push(s[j].ms) }
            if (s[j].temp !== undefined) { temp.push(s[j].temp); tempT.push(s[j].ms) }
            if (s[j].consLong !== undefined) { cons.push(s[j].consLong); consT.push(s[j].ms) }
        }
        tankChart.times = tankT; tankChart.values = tank
        tempChart.times = tempT; tempChart.values = temp
        longChart.times = consT; longChart.values = cons
        page.info = controller.infoRows()
        page.values = controller.carValues()
    }

    Component.onCompleted: reload()
    Connections { target: controller; onTripsChanged: page.reload() }
    Timer { interval: 10000; repeat: true; running: page.status === PageStatus.Active; onTriggered: page.reload() }

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height + Theme.paddingLarge

        PullDownMenu {
            MenuItem { text: qsTr("Zeitraum: 7 Tage"); onClicked: { page.days = 7; page.reload() } }
            MenuItem { text: qsTr("Zeitraum: 30 Tage"); onClicked: { page.days = 30; page.reload() } }
            MenuItem { text: qsTr("Zeitraum: 1 Jahr"); onClicked: { page.days = 365; page.reload() } }
        }

        Column {
            id: column
            width: parent.width
            spacing: Theme.paddingMedium

            IconHeader { title: qsTr("Statistik"); icon: "speed" }

            IconSection { text: qsTr("Fahrten"); icon: "history" }
            MiniChart { id: consChart; title: qsTr("Verbrauch pro Fahrt"); unit: "l/100 km" }
            MiniChart { id: kmChart; title: qsTr("Strecke pro Fahrt"); unit: "km"; decimals: 0 }

            IconSection { text: qsTr("Verlauf (%1 Tage)").arg(page.days); icon: "fuel" }
            MiniChart { id: tankChart; bars: false; title: qsTr("Tank"); unit: "%"; decimals: 0 }
            MiniChart { id: longChart; bars: false; title: qsTr("Langzeitverbrauch"); unit: "l/100 km" }
            MiniChart { id: tempChart; bars: false; title: qsTr("Außentemperatur"); unit: "°C" }

            IconSection { text: qsTr("Info aus dem Auto"); icon: "info" }
            Repeater {
                model: page.info
                delegate: DetailItem { label: modelData.key; value: modelData.value }
            }

            IconSection { text: qsTr("Alle Fahrzeugwerte (%1)").arg(page.values.length); icon: "car" }
            Label {
                visible: page.values.length === 0
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.secondaryHighlightColor
                text: qsTr("Erscheinen, sobald das Auto verbunden ist (VW, Audi, Skoda, Seat über ExLAP).")
            }
            Repeater {
                model: page.values
                delegate: DetailItem { label: modelData.key; value: String(modelData.value) }
            }
        }
        VerticalScrollDecorator {}
    }
}
