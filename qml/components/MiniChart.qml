import QtQuick 2.2
import Sailfish.Silica 1.0

// Small chart: bars (one per entry, labels below) or a line over time.
// values: numbers; labels: texts under the bars; times: ms (line mode, x axis)
Item {
    id: root
    property var values: []
    property var labels: []
    property var times: []
    property bool bars: true
    property int decimals: 1
    property string title
    property string unit
    property color color: Theme.highlightColor

    width: parent ? parent.width : Screen.width
    height: Theme.itemSizeHuge * 1.6

    function fmt(v) { return Number(v).toLocaleString(Qt.locale(), "f", decimals) }

    Label {
        id: head
        x: Theme.horizontalPageMargin
        width: parent.width - 2 * Theme.horizontalPageMargin
        font.pixelSize: Theme.fontSizeSmall
        color: Theme.highlightColor
        truncationMode: TruncationMode.Fade
        text: {
            if (root.values.length === 0) return root.title + ": " + qsTr("noch keine Daten")
            var s = 0, mn = 1e9, mx = -1e9
            for (var i = 0; i < root.values.length; ++i) { s += root.values[i]; mn = Math.min(mn, root.values[i]); mx = Math.max(mx, root.values[i]) }
            return root.title + " · Ø " + fmt(s / root.values.length) + " " + root.unit
                   + " · " + fmt(mn) + "–" + fmt(mx)
        }
    }

    Canvas {
        id: canvas
        anchors { top: head.bottom; topMargin: Theme.paddingSmall; left: parent.left; right: parent.right
                  leftMargin: Theme.horizontalPageMargin; rightMargin: Theme.horizontalPageMargin; bottom: parent.bottom }
        onPaint: {
            var ctx = getContext("2d")
            ctx.reset()
            var v = root.values
            if (v.length === 0) return
            var mn = 1e9, mx = -1e9
            for (var i = 0; i < v.length; ++i) { mn = Math.min(mn, v[i]); mx = Math.max(mx, v[i]) }
            var lo = root.bars ? 0 : Math.floor(mn - 1), hi = Math.ceil(mx + (root.bars ? 0.5 : 1))
            if (hi <= lo) hi = lo + 1
            var labelH = Theme.fontSizeTiny * 1.4
            var h = height - labelH, w = width
            ctx.font = Theme.fontSizeTiny + "px sans-serif"
            ctx.fillStyle = Theme.secondaryColor
            ctx.strokeStyle = Theme.rgba(Theme.secondaryColor, 0.3)
            ctx.lineWidth = 1
            ctx.beginPath(); ctx.moveTo(0, h); ctx.lineTo(w, h); ctx.stroke()
            if (root.bars) {
                var bw = w / v.length
                for (var k = 0; k < v.length; ++k) {
                    var bh = (h - labelH) * (v[k] - lo) / (hi - lo)
                    ctx.fillStyle = k === v.length - 1 ? root.color : Theme.rgba(root.color, 0.5)
                    ctx.fillRect(k * bw + bw * 0.15, h - bh, bw * 0.7, bh)
                    if (v.length <= 16) {
                        ctx.fillStyle = Theme.primaryColor
                        ctx.textAlign = "center"
                        ctx.fillText(fmt(v[k]), k * bw + bw / 2, h - bh - 4)
                    }
                    if (root.labels[k] && (v.length <= 12 || k % Math.ceil(v.length / 12) === 0)) {
                        ctx.fillStyle = Theme.secondaryColor
                        ctx.textAlign = "center"
                        ctx.fillText(root.labels[k], k * bw + bw / 2, height - 2)
                    }
                }
            } else {
                var t = root.times, t0 = t[0], t1 = t[t.length - 1]
                if (t1 <= t0) t1 = t0 + 1
                ctx.strokeStyle = root.color
                ctx.lineWidth = 3
                ctx.beginPath()
                for (var j = 0; j < v.length; ++j) {
                    var x = (t[j] - t0) / (t1 - t0) * w, y = h - (h - 4) * (v[j] - lo) / (hi - lo)
                    // gap of more than 2 h (car off): new line
                    if (j === 0 || t[j] - t[j - 1] > 7200000) ctx.moveTo(x, y); else ctx.lineTo(x, y)
                }
                ctx.stroke()
                ctx.fillStyle = Theme.secondaryColor
                ctx.textAlign = "left"
                ctx.fillText(fmt(hi) + " " + root.unit, 0, Theme.fontSizeTiny)
                ctx.fillText(new Date(t0).toLocaleDateString(Qt.locale(), "dd.MM."), 0, height - 2)
                ctx.textAlign = "right"
                ctx.fillText(new Date(t1).toLocaleDateString(Qt.locale(), "dd.MM."), w, height - 2)
            }
        }
    }
    onValuesChanged: canvas.requestPaint()
}
