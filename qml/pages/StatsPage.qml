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
    property var fuelLog: []
    property var fuelSum: ({})
    property var fun: ({})
    function n(v, d) { return Number(v || 0).toLocaleString(Qt.locale(), "f", d === undefined ? 0 : d) }

    function reload() {
        var t = controller.trips().slice(0, 30).reverse() // oldest first
        var c = [], cl = [], tt = [], tl = [], km = [], kl = [], sc = [], sl = []
        for (var i = 0; i < t.length; ++i) {
            if (t[i].cons > 0) { c.push(t[i].cons); cl.push(t[i].date) }
            if (t[i].score >= 0) { sc.push(t[i].score); sl.push(t[i].date) }
            if (t[i].tempC > -999) { tt.push(t[i].tempC); tl.push(t[i].date) }
            km.push(t[i].km); kl.push(t[i].date)
        }
        consChart.values = c; consChart.labels = cl
        scoreChart.values = sc; scoreChart.labels = sl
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
        page.fun = controller.funStats()
        page.fuelLog = controller.fuelLogEntries()
        page.fuelSum = controller.fuelLogSummary()
        heat.requestPaint()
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

            // Efficiency of the last trip
            Item {
                visible: page.fun.score >= 0
                width: parent.width
                height: visible ? scoreRow.height + Theme.paddingLarge : 0
                Row {
                    id: scoreRow
                    x: Theme.horizontalPageMargin
                    spacing: Theme.paddingLarge
                    Label {
                        text: page.fun.score >= 0 ? page.fun.score : ""
                        font.pixelSize: Theme.fontSizeHuge * 1.4
                        color: page.fun.score >= 75 ? "#3cb46e" : page.fun.score >= 50 ? Theme.highlightColor : "#e0a030"
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        width: page.width - 2 * Theme.horizontalPageMargin - Theme.fontSizeHuge * 2.4
                        Label { text: qsTr("Effizienz der letzten Fahrt") + (page.fun.scoreAvg >= 0 ? qsTr(" · Ø ") + page.fun.scoreAvg : "")
                                font.pixelSize: Theme.fontSizeSmall; color: Theme.highlightColor; width: parent.width; wrapMode: Text.Wrap }
                        Label { text: page.fun.scoreTip || ""; font.pixelSize: Theme.fontSizeSmall; width: parent.width; wrapMode: Text.Wrap }
                        Label {
                            property var p: page.fun.scoreParts || {}
                            text: qsTr("Verbrauch %1/50 · Sanftheit %2/30 · Fahrprofil %3/20").arg(p.cons || 0).arg(p.smooth || 0).arg(p.profile || 0)
                            font.pixelSize: Theme.fontSizeExtraSmall; color: Theme.secondaryColor; width: parent.width; wrapMode: Text.Wrap
                        }
                    }
                }
            }

            IconSection { text: page.fun.month ? page.fun.month.name : qsTr("Dieser Monat"); icon: "history" }
            Flow {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                spacing: Theme.paddingMedium
                Repeater {
                    model: page.fun.month ? [
                        { v: page.n(page.fun.month.km), u: "km" },
                        { v: page.n(page.fun.month.trips), u: qsTr("Fahrten") },
                        { v: page.n(page.fun.month.hours, 1), u: qsTr("Stunden") },
                        { v: page.n(page.fun.month.liters, 1), u: qsTr("Liter") },
                        { v: page.n(page.fun.month.euro), u: "€ (" + page.n(page.fun.price, 3) + " €/l)" },
                        { v: page.n(page.fun.month.co2), u: "kg CO₂" } ] : []
                    delegate: Column {
                        width: (column.width - 2 * Theme.horizontalPageMargin - 2 * Theme.paddingMedium) / 3
                        Label { text: modelData.v; font.pixelSize: Theme.fontSizeExtraLarge; color: Theme.highlightColor }
                        Label { text: modelData.u; font.pixelSize: Theme.fontSizeExtraSmall; color: Theme.secondaryColor
                                width: parent.width; truncationMode: TruncationMode.Fade }
                    }
                }
            }
            DetailItem {
                visible: !!page.fun.grade
                label: qsTr("Fahrstil (letzte Fahrt)")
                value: page.fun.grade + " – " + ({A: qsTr("sehr sanft"), B: qsTr("sanft"), C: qsTr("normal"), D: qsTr("sportlich"), E: qsTr("wild")})[page.fun.grade]
            }

            IconSection { text: qsTr("Fahrten"); icon: "history" }
            MiniChart { id: scoreChart; title: qsTr("Effizienz pro Fahrt"); unit: qsTr("Punkte"); decimals: 0; color: "#3cb46e" }
            MiniChart { id: consChart; title: qsTr("Verbrauch pro Fahrt"); unit: "l/100 km" }
            MiniChart { id: kmChart; title: qsTr("Strecke pro Fahrt"); unit: "km"; decimals: 0 }

            IconSection { text: qsTr("Verlauf (%1 Tage)").arg(page.days); icon: "fuel" }
            MiniChart { id: tankChart; bars: false; title: qsTr("Tank"); unit: "%"; decimals: 0 }
            MiniChart { id: longChart; bars: false; title: qsTr("Langzeitverbrauch"); unit: "l/100 km" }
            MiniChart { id: tempChart; bars: false; title: qsTr("Außentemperatur"); unit: "°C" }

            IconSection { text: qsTr("Wann du fährst"); icon: "history" }
            Canvas {
                id: heat
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                height: width * 0.42
                onPaint: {
                    var ctx = getContext("2d")
                    ctx.reset()
                    var h = page.fun.heat || []
                    if (h.length !== 168) return
                    var mx = 1
                    for (var i = 0; i < 168; ++i) mx = Math.max(mx, h[i])
                    var lw = Theme.fontSizeTiny * 1.8, cw = (width - lw) / 24, ch = (height - Theme.fontSizeTiny * 1.4) / 7
                    var days = ["Mo", "Di", "Mi", "Do", "Fr", "Sa", "So"]
                    ctx.font = Theme.fontSizeTiny + "px sans-serif"
                    for (var d = 0; d < 7; ++d) {
                        ctx.fillStyle = Theme.secondaryColor
                        ctx.textAlign = "left"
                        ctx.fillText(days[d], 0, d * ch + ch * 0.75)
                        for (var hr = 0; hr < 24; ++hr) {
                            var v = h[d * 24 + hr]
                            ctx.fillStyle = v > 0 ? Theme.rgba(Theme.highlightColor, 0.15 + 0.85 * v / mx) : Theme.rgba(Theme.secondaryColor, 0.08)
                            ctx.fillRect(lw + hr * cw + 1, d * ch + 1, cw - 2, ch - 2)
                        }
                    }
                    ctx.fillStyle = Theme.secondaryColor
                    ctx.textAlign = "center"
                    for (var t = 0; t <= 24; t += 6) ctx.fillText(t + "", lw + t * cw, height - 2)
                }
            }

            IconSection { text: qsTr("Rekorde"); icon: "star" }
            Repeater {
                model: page.fun.records || []
                delegate: DetailItem { label: modelData.title + " (" + modelData.when + ")"; value: modelData.value + "\n" + modelData.route }
            }

            IconSection { text: qsTr("Tankbuch"); icon: "fuel" }
            Label {
                visible: page.fuelLog.length === 0
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.secondaryHighlightColor
                text: qsTr("Füllt sich von selbst: SailAuto erkennt das Tanken am Tankstand des Autos (ExLAP), den Preis von der Tankstelle.")
            }
            DetailItem {
                visible: page.fuelLog.length > 0
                label: qsTr("Dieser Monat")
                value: page.n(page.fuelSum.monthLitres || 0, 0) + " l · " + page.n(page.fuelSum.monthCost || 0, 2) + " €"
            }
            DetailItem {
                visible: page.fuelLog.length > 0
                label: qsTr("Dieses Jahr")
                value: page.n(page.fuelSum.yearLitres || 0, 0) + " l · " + page.n(page.fuelSum.yearCost || 0, 2) + " €"
            }
            Repeater {
                model: page.fuelLog.slice(0, 20)
                delegate: ListItem {
                    contentHeight: fuelCol.height + Theme.paddingMedium
                    menu: ContextMenu {
                        MenuItem {
                            text: qsTr("Löschen")
                            onClicked: { controller.removeFuelEntry(modelData.t); page.reload() }
                        }
                    }
                    Column {
                        id: fuelCol
                        x: Theme.horizontalPageMargin
                        width: parent.width - 2 * Theme.horizontalPageMargin
                        anchors.verticalCenter: parent.verticalCenter
                        Label {
                            width: parent.width
                            truncationMode: TruncationMode.Fade
                            text: page.n(modelData.litres, 1) + " l · " + page.n(modelData.cost, 2) + " €"
                                  + (modelData.cons ? " · " + page.n(modelData.cons, 1) + " l/100 km" : "")
                        }
                        Label {
                            width: parent.width
                            truncationMode: TruncationMode.Fade
                            font.pixelSize: Theme.fontSizeExtraSmall
                            color: Theme.secondaryColor
                            text: modelData.date + " · " + page.n(modelData.price, 3) + " €/l"
                                  + (modelData.station ? " · " + modelData.station : "")
                        }
                    }
                }
            }

            IconSection { text: qsTr("Vorschau und Spaß"); icon: "info" }
            DetailItem { visible: !!page.fun.refuel; label: qsTr("Nächstes Tanken"); value: page.fun.refuel || "" }
            DetailItem { visible: !!page.fun.service; label: qsTr("Service"); value: page.fun.service || "" }
            DetailItem { visible: page.fun.kmPerDay > 0; label: qsTr("Im Schnitt pro Tag"); value: page.n(page.fun.kmPerDay, 1) + " km" }
            DetailItem { visible: page.fun.odo > 0; label: qsTr("Kilometerstand"); value: page.n(page.fun.odo) + " km" }
            DetailItem {
                visible: page.fun.totalKm > 0
                label: qsTr("Mit SailAuto gefahren")
                value: page.n(page.fun.totalKm) + " km = " + page.n(page.fun.earth, 1) + qsTr(" % um die Erde, ")
                       + page.n(page.fun.moon, 2) + qsTr(" % zum Mond")
            }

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
