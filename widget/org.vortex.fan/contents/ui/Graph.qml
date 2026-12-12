// SPDX-License-Identifier: GPL-2.0-only
// Mini graph of temperatures (CPU white, GPU grey dashed) and fan speed (fill) while the card is open.
// Repaints only on new data, no animations.
import QtQuick
import "."

Rectangle {
    id: graph

    property var history: []
    property int maxPoints: 120
    readonly property real tMin: 30
    readonly property real tMax: 100

    radius: Theme.radius
    color: Theme.tile
    border.width: 1
    border.color: Theme.tileBorder
    implicitHeight: 96

    onHistoryChanged: canvas.requestPaint()

    Canvas {
        id: canvas
        anchors { fill: parent; margins: 10; topMargin: 22 }
        renderStrategy: Canvas.Cooperative

        function ty(t) { return height - (Math.max(graph.tMin, Math.min(graph.tMax, t)) - graph.tMin) / (graph.tMax - graph.tMin) * height; }
        function tx(i) { return width - (graph.history.length - 1 - i) * width / (graph.maxPoints - 1); }

        onPaint: {
            const ctx = getContext("2d");
            const h = graph.history;
            ctx.reset();
            // grid: 50 / 70 / 90 °C
            ctx.strokeStyle = Qt.rgba(1, 1, 1, 0.08);
            ctx.lineWidth = 1;
            for (const t of [50, 70, 90]) {
                ctx.beginPath();
                ctx.moveTo(0, Math.round(ty(t)) + 0.5);
                ctx.lineTo(width, Math.round(ty(t)) + 0.5);
                ctx.stroke();
            }
            if (h.length < 2)
                return;
            // fan speed as a fill (0..100 % over the full height)
            ctx.fillStyle = Qt.rgba(1, 1, 1, 0.07);
            ctx.beginPath();
            ctx.moveTo(tx(0), height);
            for (let i = 0; i < h.length; i++)
                ctx.lineTo(tx(i), height - Math.max(0, h[i].pct) / 100 * height);
            ctx.lineTo(tx(h.length - 1), height);
            ctx.closePath();
            ctx.fill();
            // GPU
            ctx.strokeStyle = Theme.accent;
            ctx.lineWidth = 1.5;
            ctx.setLineDash([3, 3]);
            ctx.beginPath();
            let pen = false;
            for (let i = 0; i < h.length; i++) {
                if (h[i].gpu < 0) { pen = false; continue; }
                if (pen) ctx.lineTo(tx(i), ty(h[i].gpu)); else ctx.moveTo(tx(i), ty(h[i].gpu));
                pen = true;
            }
            ctx.stroke();
            ctx.setLineDash([]);
            // CPU
            ctx.strokeStyle = Theme.text;
            ctx.lineWidth = 1.5;
            ctx.beginPath();
            pen = false;
            for (let i = 0; i < h.length; i++) {
                if (h[i].cpu < 0) { pen = false; continue; }
                if (pen) ctx.lineTo(tx(i), ty(h[i].cpu)); else ctx.moveTo(tx(i), ty(h[i].cpu));
                pen = true;
            }
            ctx.stroke();
        }
    }

    // legend
    Row {
        anchors { left: parent.left; top: parent.top; margins: 10; topMargin: 6 }
        spacing: 12
        Repeater {
            model: [ { n: "CPU °C", c: Theme.text, dash: false }, { n: "GPU °C", c: Theme.accent, dash: true },
                     { n: "speed", c: Qt.rgba(1, 1, 1, 0.25), dash: false } ]
            Row {
                required property var modelData
                spacing: 4
                Rectangle {
                    width: 10; height: modelData.dash ? 1.5 : (modelData.n === "speed" ? 6 : 1.5)
                    anchors.verticalCenter: parent.verticalCenter
                    color: modelData.c
                }
                Text { text: modelData.n; color: Theme.textFaint; font.family: Theme.textFont; font.pixelSize: 10 }
            }
        }
    }
    Text {
        anchors { right: parent.right; top: parent.top; margins: 10; topMargin: 6 }
        text: graph.history.length < 2 ? "recording while open" : ""
        color: Theme.textFaint
        font.family: Theme.textFont
        font.pixelSize: 10
    }
}
