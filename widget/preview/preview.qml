// SPDX-License-Identifier: GPL-2.0-only
// Card preview over the wallpaper: qml preview.qml -- <background.png> <out.png> <seconds> [mock]
import QtQuick
import QtQuick.Window
import QtQuick.Effects
import "../org.vortex.fan/contents/ui"

Window {
    id: w
    readonly property var args: Qt.application.arguments.slice(Qt.application.arguments.indexOf("--") + 1)
    width: card.implicitWidth + 48
    height: card.implicitHeight + 48
    visible: true
    color: "black"

    // background: top-right corner of the wallpaper (where the popup opens); blur and glass under the card
    Image { id: bg; source: "file://" + w.args[0]; width: 1920; height: 1080; x: w.width + 20 - 1920; y: -34
        fillMode: Image.PreserveAspectCrop }
    ShaderEffectSource { id: crop; sourceItem: bg; sourceRect: Qt.rect(24, 24, card.implicitWidth, card.implicitHeight)
        width: card.implicitWidth; height: card.implicitHeight; visible: false }
    Rectangle { id: mask; width: card.implicitWidth; height: card.implicitHeight; radius: 20; visible: false; layer.enabled: true }
    MultiEffect { x: 24; y: 24; width: card.implicitWidth; height: card.implicitHeight; source: crop
        blurEnabled: true; blur: 1; blurMax: 48; maskEnabled: true; maskSource: mask }
    Rectangle { x: 24; y: 24; width: card.implicitWidth; height: card.implicitHeight; radius: 20
        color: Qt.rgba(0, 0, 0, 0.60); border.width: 1; border.color: Qt.rgba(1, 1, 1, 0.20) }

    Backend { id: real; polling: true }
    Loader { id: mockL; active: w.args[3] === "mock"; source: "Mock.qml" }
    Card { id: card; x: 24; y: 24; backend: mockL.item ? mockL.item : real }

    Timer { interval: Number(w.args[2]) * 1000; running: true
        onTriggered: w.contentItem.grabToImage(r => { r.saveToFile(w.args[1]); Qt.quit(); }) }
}
