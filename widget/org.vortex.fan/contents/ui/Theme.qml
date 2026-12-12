// SPDX-License-Identifier: GPL-2.0-only
// Vortex colours and fonts (docs/design.md): white text, neutral grey accent, colour only for warnings.
pragma Singleton
import QtQuick

QtObject {
    readonly property color text: "#ffffff"
    readonly property color textDim: Qt.rgba(1, 1, 1, 0.60)
    readonly property color textFaint: Qt.rgba(1, 1, 1, 0.38)
    readonly property color accent: "#C8C8C8"
    readonly property color hot: "#FF9F0A"	// ≥ 85 °C
    readonly property color alarm: "#FF453A"	// ≥ 95 °C / protection
    readonly property color tile: Qt.rgba(1, 1, 1, 0.06)
    readonly property color tileBorder: Qt.rgba(1, 1, 1, 0.12)
    readonly property color pill: Qt.rgba(1, 1, 1, 0.08)
    readonly property int radius: 14
    readonly property string display: "SF Pro Display"
    readonly property string textFont: "SF Pro Text"

    function tempColor(t) {
        if (t >= 95) return alarm;
        if (t >= 85) return hot;
        return text;
    }
}
