// SPDX-License-Identifier: GPL-2.0-only
// Fan tile: speed in large type, temperature below.
import QtQuick
import QtQuick.Layouts
import "."

Rectangle {
    id: tile

    property string title
    property int rpm: -1
    property real temp: -1
    property string tempNote: ""	// shown instead of the temperature: "asleep", "on battery"

    radius: Theme.radius
    color: Theme.tile
    border.width: 1
    border.color: Theme.tileBorder
    implicitHeight: col.implicitHeight + 24

    function fmtRpm(v) {
        if (v < 0)
            return "—";
        // thousands separator: thin space, as in macOS
        return v >= 1000 ? Math.floor(v / 1000) + " " + String(v % 1000).padStart(3, "0") : String(v);
    }

    ColumnLayout {
        id: col
        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 12 }
        spacing: 2

        Text {
            text: tile.title
            color: Theme.textDim
            font.family: Theme.textFont
            font.pixelSize: 12
            font.weight: Font.Medium
        }
        RowLayout {
            spacing: 4
            Text {
                text: tile.fmtRpm(tile.rpm)
                color: Theme.text
                font.family: Theme.display
                font.pixelSize: 28
                font.weight: Font.Medium
            }
            Text {
                text: "RPM"
                color: Theme.textDim
                font.family: Theme.textFont
                font.pixelSize: 11
                Layout.alignment: Qt.AlignBaseline
            }
        }
        Text {
            text: tile.tempNote !== "" ? tile.tempNote : (tile.temp >= 0 ? Math.round(tile.temp) + " °C" : "— °C")
            color: tile.tempNote !== "" ? Theme.textFaint : Theme.tempColor(tile.temp)
            font.family: Theme.textFont
            font.pixelSize: 13
        }
    }
}
