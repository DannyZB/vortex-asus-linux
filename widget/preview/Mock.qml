// SPDX-License-Identifier: GPL-2.0-only
// Fake data for screenshots of other states (no service needed).
import QtQuick
QtObject {
    property bool available: true
    property string mode: "manual"
    property string control: "manual"
    property bool onAC: false
    readonly property string sourceText: onAC ? "on AC" : "on battery"
    property int nvmeFloor: 0
    property int percent: 35
    property int manualPercent: 35
    property real cpuTemp: 61
    property real gpuTemp: -1
    property bool gpuActive: false
    property int cpuRpm: 1290
    property int gpuRpm: 1560
    property string lastError: ""
    readonly property int historyMax: 120
    property var history: []
    readonly property var modes: [ { id: "quiet", name: "Silent" }, { id: "balance", name: "Balanced" },
        { id: "games", name: "Gaming" }, { id: "max", name: "Max" }, { id: "manual", name: "Manual" } ]
    property bool alarm: false
    property bool warning: false
    property string statusText: "Vortex in control · manual"
    function setMode(m) { mode = m; }
    function setManual(p) { manualPercent = p; }
    Component.onCompleted: {
        const h = [];
        for (let i = 0; i < 90; i++)
            h.push({ cpu: 52 + 10 * Math.sin(i / 9) + (i > 60 ? (i - 60) * 0.4 : 0), gpu: -1, pct: i < 40 ? 15 + i * 0.3 : 35 });
        history = h;
    }
}
