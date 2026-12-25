import QtQuick 2.2
import Sailfish.Silica 1.0

// The last five minutes in dBm. A gap: no network, or the technology changed
// (4G and 3G values cannot be compared).
Canvas {
    id: canvas
    property var values: []
    readonly property int dbmTop: -60
    readonly property int dbmBottom: -130

    height: Theme.itemSizeHuge * 1.5
    onValuesChanged: requestPaint()
    onWidthChanged: requestPaint()
    onPaint: {
        var ctx = getContext("2d")
        ctx.reset()
        function y(dbm) { return height * (dbmTop - Math.max(dbmBottom, Math.min(dbmTop, dbm))) / (dbmTop - dbmBottom) }
        ctx.font = Theme.fontSizeTiny + "px sans-serif"
        ctx.lineWidth = 1
        for (var g = dbmTop - 10; g > dbmBottom; g -= 20) {
            ctx.strokeStyle = Theme.rgba(Theme.secondaryColor, 0.3)
            ctx.beginPath(); ctx.moveTo(0, y(g)); ctx.lineTo(width, y(g)); ctx.stroke()
            ctx.fillStyle = Theme.secondaryColor
            ctx.fillText(g + " dBm", 0, y(g) - 4)
        }
        var slots = 60, step = width / (slots - 1), first = slots - values.length
        ctx.strokeStyle = Theme.highlightColor
        ctx.fillStyle = Theme.highlightColor
        ctx.lineWidth = 4
        ctx.beginPath()
        var pen = false, tech = ""
        for (var i = 0; i < values.length; ++i) {
            var v = values[i]
            if (v.dbm === undefined) { pen = false; continue }
            var x = (first + i) * step
            if (pen && v.tech === tech) ctx.lineTo(x, y(v.dbm)); else ctx.moveTo(x, y(v.dbm))
            pen = true
            tech = v.tech
        }
        ctx.stroke()
        if (pen) { ctx.beginPath(); ctx.arc(width - 6, y(values[values.length - 1].dbm), 6, 0, 2 * Math.PI); ctx.fill() }
    }
}
