// SPDX-License-Identifier: GPL-2.0-only
// Vortex Temperatures: "CPU 47 °C  GPU 44 °C" in the panel, from vortexd over the system D-Bus.
// Looks like the System Monitor text-only face (same LegendDelegate and Formatter), in semibold like the panel clock.
// No polling: vortexd signals CpuTemp / GpuTemp when the whole-degree value changes.
// GPU is shown only when vortexd reads it (on AC with the RTX already active), so the RTX is never woken.
import QtQuick
import QtQuick.Layouts
import org.kde.plasma.plasmoid
import org.kde.kirigami as Kirigami
import org.kde.quickcharts.controls as ChartsControls
import org.kde.ksysguard.formatter as Formatter
import org.kde.plasma.workspace.dbus as DBus

PlasmoidItem {
    id: root

    preferredRepresentation: fullRepresentation

    // D-Bus values without a native QML type arrive wrapped in an object with a value field
    function v(x, def) {
        if (x === undefined || x === null)
            return def;
        return (typeof x === "object" && x.value !== undefined) ? x.value : x;
    }

    readonly property bool available: watcher.registered
    readonly property real cpuTemp: v(props.properties.CpuTemp, -1)
    readonly property real gpuTemp: v(props.properties.GpuTemp, -1)

    readonly property var items: {
        const unit = Formatter.Units.UnitCelsius;
        const list = [{
            name: "CPU",
            value: available && cpuTemp >= 0 ? Formatter.Formatter.formatValueWithPrecision(Math.round(cpuTemp), unit, 0) : "—"
        }];
        if (available && gpuTemp >= 0)
            list.push({ name: "GPU", value: Formatter.Formatter.formatValueWithPrecision(Math.round(gpuTemp), unit, 0) });
        return list;
    }

    toolTipMainText: "Vortex"
    toolTipSubText: available ? "CPU and GPU temperatures from vortexd" : "vortexd is not running"

    DBus.DBusServiceWatcher {
        id: watcher
        busType: DBus.BusType.System
        watchedService: "org.vortex.Fan1"
        onRegisteredChanged: if (registered) props.updateAll()
    }

    DBus.Properties {
        id: props
        busType: DBus.BusType.System
        service: "org.vortex.Fan1"
        path: "/org/vortex/Fan1"
        iface: "org.vortex.Fan1"
    }

    fullRepresentation: GridLayout {
        id: layout

        // Semibold (600), to match the panel clock (fontWeight=600)
        readonly property font textFont: Qt.font({
            family: Kirigami.Theme.defaultFont.family,
            pointSize: Kirigami.Theme.defaultFont.pointSize,
            weight: Font.DemiBold
        })

        columnSpacing: Kirigami.Units.smallSpacing
        rowSpacing: 1
        rows: 1
        Layout.preferredWidth: {
            let w = 0;
            for (let i = 0; i < repeater.count; i++)
                if (repeater.itemAt(i))
                    w += repeater.itemAt(i).Layout.preferredWidth;
            return w + Math.max(0, repeater.count - 1) * columnSpacing;
        }
        Layout.minimumWidth: Layout.preferredWidth
        Layout.maximumWidth: Layout.preferredWidth

        Repeater {
            id: repeater
            model: root.items
            ChartsControls.LegendDelegate {
                required property var modelData
                Layout.fillWidth: true
                Layout.minimumWidth: minimumWidth
                Layout.preferredWidth: preferredWidth
                Layout.alignment: Qt.AlignLeft | Qt.AlignVCenter
                name: modelData.name
                shortName: modelData.name
                value: modelData.value
                color: "transparent"
                font: layout.textFont
                maximumValueWidth: Formatter.Formatter.maximumLength(Formatter.Units.UnitCelsius, layout.textFont)
            }
        }
    }
}
