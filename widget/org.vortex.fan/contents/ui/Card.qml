// SPDX-License-Identifier: GPL-2.0-only
// Vortex card contents. Plain QtQuick (no Plasma API), so the preview looks exactly like the panel popup.
import QtQuick
import QtQuick.Layouts
import "."

Item {
    id: card

    required property var backend
    readonly property var b: backend

    implicitWidth: 416
    implicitHeight: col.implicitHeight + 32

    // percent while the slider is dragged (so the value does not jump on service replies)
    property int dragPct: -1

    ColumnLayout {
        id: col
        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 16 }
        spacing: 12

        // Header
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                text: "Vortex"
                color: Theme.text
                font.family: Theme.display
                font.pixelSize: 17
                font.weight: Font.DemiBold
            }
            Item { Layout.fillWidth: true }
            Text {
                visible: card.b.available
                text: (card.b.onAC ? "on AC" : "on battery") + " · " + (card.b.percent >= 0 ? card.b.percent + " %" : "auto")
                color: Theme.textDim
                font.family: Theme.textFont
                font.pixelSize: 12
            }
        }

        // Fan speeds and temperatures
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            Tile {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                title: "CPU"
                rpm: card.b.cpuRpm
                temp: card.b.cpuTemp
            }
            Tile {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                title: "GPU"
                rpm: card.b.gpuRpm
                temp: card.b.gpuTemp
                tempNote: !card.b.available ? "" : !card.b.gpuActive ? "RTX asleep" : card.b.gpuTemp < 0 ? "unavailable" : ""
            }
        }

        // Modes: segmented control
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 34
            radius: 10
            color: Theme.pill
            opacity: card.b.available ? 1 : 0.4

            Row {
                id: seg
                anchors { fill: parent; margins: 3 }
                Repeater {
                    model: card.b.modes
                    Rectangle {
                        id: segBtn
                        required property var modelData
                        readonly property bool active: card.b.mode === modelData.id
                        width: seg.width / card.b.modes.length
                        height: seg.height
                        radius: 8
                        color: active ? Qt.rgba(1, 1, 1, 0.22) : (ma.containsMouse ? Qt.rgba(1, 1, 1, 0.07) : "transparent")
                        Text {
                            anchors.centerIn: parent
                            text: segBtn.modelData.name
                            color: segBtn.active ? Theme.text : Theme.textDim
                            font.family: Theme.textFont
                            font.pixelSize: 12
                            font.weight: segBtn.active ? Font.DemiBold : Font.Normal
                        }
                        MouseArea {
                            id: ma
                            anchors.fill: parent
                            hoverEnabled: true
                            enabled: card.b.available
                            cursorShape: Qt.PointingHandCursor
                            onClicked: if (!segBtn.active) card.b.setMode(segBtn.modelData.id)
                        }
                    }
                }
            }
        }

        // Manual: slider, 0 % or 10–100 % (step 5)
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6
            visible: card.b.mode === "manual"

            RowLayout {
                Layout.fillWidth: true
                Text {
                    text: card.b.nvmeFloor > 0 ? "Manual minimum" : "Manual speed"
                    color: Theme.textDim
                    font.family: Theme.textFont
                    font.pixelSize: 12
                }
                Item { Layout.fillWidth: true }
                Text {
                    readonly property int v: card.dragPct >= 0 ? card.dragPct : card.b.manualPercent
                    text: v === 0 && card.b.nvmeFloor === 0 ? "stop" : v + " %"
                    color: Theme.text
                    font.family: Theme.textFont
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
            }
            Item {
                id: slider
                Layout.fillWidth: true
                implicitHeight: 22
                readonly property int value: card.dragPct >= 0 ? card.dragPct : card.b.manualPercent
                readonly property real pos: value / 100

                function pctAt(x) {
                    let p = Math.round(Math.max(0, Math.min(1, x / width)) * 20) * 5;
                    return p > 0 && p < 10 ? 10 : p;
                }
                Rectangle {
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter }
                    height: 4
                    radius: 2
                    color: Qt.rgba(1, 1, 1, 0.14)
                    Rectangle {
                        width: parent.width * slider.pos
                        height: parent.height
                        radius: 2
                        color: Theme.accent
                    }
                }
                Rectangle {
                    x: slider.pos * (slider.width - width)
                    anchors.verticalCenter: parent.verticalCenter
                    width: 18; height: 18; radius: 9
                    color: "#ffffff"
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onPressed: mouse => card.dragPct = slider.pctAt(mouse.x)
                    onPositionChanged: mouse => card.dragPct = slider.pctAt(mouse.x)
                    onReleased: {
                        // one command to the service, on release
                        if (card.dragPct >= 0 && card.dragPct !== card.b.manualPercent)
                            card.b.setManual(card.dragPct);
                        releaseHold.restart();
                    }
                }
                Timer { id: releaseHold; interval: 1500; onTriggered: card.dragPct = -1 }
            }
        }

        // Graph
        Graph {
            Layout.fillWidth: true
            history: card.b.history
            maxPoints: card.b.historyMax
        }


        // Status line
        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Rectangle {
                implicitWidth: 7; implicitHeight: 7; radius: 3.5
                color: card.b.alarm ? Theme.alarm : card.b.warning ? Theme.hot : (card.b.available ? Theme.accent : Theme.textFaint)
            }
            Text {
                Layout.fillWidth: true
                text: card.b.lastError !== "" ? card.b.lastError : card.b.statusText
                color: card.b.lastError !== "" || card.b.warning ? Theme.hot : card.b.alarm ? Theme.alarm : Theme.textDim
                elide: Text.ElideRight
                font.family: Theme.textFont
                font.pixelSize: 11
            }
        }
    }
}
