// SPDX-License-Identifier: GPL-2.0-only
// Link to vortexd over the system D-Bus (org.vortex.Fan1).
// Collapsed: only the PropertiesChanged signal (Mode, ManualPercent, OnAC, Control), no polling.
// Card open (polling = true): GetAll every 1 s on AC / 2 s on battery, plus history for the graph.
// The widget never touches hardware: everything comes from the service (the RTX is never woken).
import QtQuick
import org.kde.plasma.workspace.dbus as DBus

QtObject {
    id: backend

    property bool polling: false
    readonly property bool available: watcher.registered

    readonly property var p: props.properties
    // D-Bus values without a native QML type (e.g. u) arrive wrapped in an object with a value field
    function v(x, def) {
        if (x === undefined || x === null)
            return def;
        return (typeof x === "object" && x.value !== undefined) ? x.value : x;
    }
    readonly property string mode: v(p.Mode, "")
    readonly property string control: v(p.Control, "")
    readonly property bool onAC: v(p.OnAC, true)
    readonly property string sourceText: !v(p.PowerSourceKnown, true) ? "power source unknown" :
                                         onAC ? "on AC" : "on battery"
    readonly property int percent: v(p.Percent, -1)
    readonly property int manualPercent: v(p.ManualPercent, 50)
    readonly property real cpuTemp: v(p.CpuTemp, -1)
    readonly property real nvmeTemp: v(p.NvmeTemp, -1)
    readonly property int nvmeFloor: v(p.NvmeFloor, 0)
    readonly property real gpuTemp: v(p.GpuTemp, -1)
    readonly property bool gpuActive: v(p.GpuActive, false)
    readonly property int cpuRpm: v(p.CpuRpm, -1)
    readonly property int gpuRpm: v(p.GpuRpm, -1)

    readonly property var modes: [
        { id: "quiet", name: "Silent" },
        { id: "balance", name: "Balanced" },
        { id: "games", name: "Gaming" },
        { id: "max", name: "Max" },
        { id: "manual", name: "Manual" }
    ]
    function modeName(id) {
        for (const m of modes)
            if (m.id === id)
                return m.name;
        return "—";
    }

    // Warnings are shown by colour only (orange = hot, red = emergency)
    readonly property bool alarm: available && control === "emergency"
    readonly property bool warning: available && (control === "ec-auto" || control === "hold" || control.endsWith("-fail"))

    readonly property string statusText: {
        if (!available)
            return "Fan service offline · check cooling";
        switch (control) {
        case "curve": return "Vortex in control · curve";
        case "manual": return nvmeFloor > 0 ? "Manual minimum" : "Manual speed";
        case "nvme": return nvmeTemp >= 0 ? "SSD " + Math.round(nvmeTemp) + " °C · minimum " + nvmeFloor + " %" : "SSD curve";
        case "boost": return "Temporary boost · 100 %";
        case "nvme-fail": return "SSD sensor unavailable · check cooling";
        case "rpm-fail": return "Fan stalled or RPM unavailable";
        case "gpu-fail": return "GPU sensor unavailable · check cooling";
        case "write-fail": return "Fan controller error · check cooling";
        case "max": return "Vortex in control · max";
        case "emergency": return "protection triggered · 100 %";
        case "hold": return "sensor read failed · holding speed";
        case "ec-auto": return "laptop in control (CPU sensor)";
        case "paused": return "sleeping";
        default: return "…";
        }
    }
    readonly property string tooltip: available
        ? modeName(mode) + " · " + sourceText + "\n" + statusText
        : statusText

    // Graph history: collected only while the card is open
    readonly property int historyMax: 120
    property var history: []
    property string lastError: ""

    property DBus.DBusServiceWatcher watcher: DBus.DBusServiceWatcher {
        busType: DBus.BusType.System
        watchedService: "org.vortex.Fan1"
        onRegisteredChanged: if (registered) props.updateAll()
    }

    property DBus.Properties props: DBus.Properties {
        busType: DBus.BusType.System
        service: "org.vortex.Fan1"
        path: "/org/vortex/Fan1"
        iface: "org.vortex.Fan1"
        onRefreshed: if (backend.polling) backend.pushHistory()
    }

    property Timer timer: Timer {
        interval: backend.onAC ? 1000 : 2000
        repeat: true
        triggeredOnStart: true
        running: backend.polling && backend.available
        onTriggered: props.updateAll()
    }

    onPollingChanged: if (!polling) history = []

    function pushHistory() {
        const h = history.slice(-(historyMax - 1));
        h.push({ cpu: cpuTemp, gpu: gpuTemp, pct: percent });
        history = h;
    }

    function call(member, signature, args) {
        const msg = {
            "service": "org.vortex.Fan1",
            "path": "/org/vortex/Fan1",
            "iface": "org.vortex.Fan1",
            "member": member,
            "arguments": args,
            "inSignature": signature
        };
        const reply = DBus.SystemBus.asyncCall(msg);
        reply.finished.connect(() => {
            backend.lastError = reply.isError ? (reply.error.message || "D-Bus error") : "";
            reply.destroy();
            props.updateAll();
        });
    }
    function setMode(id) { call("SetMode", "s", [id]); }
    function setManual(pct) { call("SetManualPercent", "u", [pct]); }
}
