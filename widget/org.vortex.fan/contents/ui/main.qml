// SPDX-License-Identifier: GPL-2.0-only
// Vortex panel widget: monochrome fan icon; click opens the glass card.
import QtQuick
import QtQuick.Layouts
import org.kde.plasma.plasmoid
import org.kde.plasma.core as PlasmaCore
import org.kde.kirigami as Kirigami
import "."

PlasmoidItem {
    id: root

    Backend {
        id: fanBackend
        polling: root.expanded	// poll only while the card is open
    }

    Plasmoid.icon: "fan-symbolic"
    Plasmoid.status: fanBackend.alarm || fanBackend.warning ? PlasmaCore.Types.NeedsAttentionStatus : PlasmaCore.Types.ActiveStatus
    toolTipMainText: "Vortex"
    toolTipSubText: fanBackend.tooltip

    compactRepresentation: MouseArea {
        hoverEnabled: true
        onClicked: root.expanded = !root.expanded
        Kirigami.Icon {
            anchors.centerIn: parent
            width: Math.min(parent.width, parent.height, Kirigami.Units.iconSizes.small)
            height: width
            source: "fan-symbolic"
            isMask: true
            color: fanBackend.alarm ? Theme.alarm : fanBackend.warning ? Theme.hot : Kirigami.Theme.textColor
            opacity: fanBackend.available ? 1 : 0.45
        }
    }

    fullRepresentation: Item {
        Layout.preferredWidth: card.implicitWidth
        Layout.preferredHeight: card.implicitHeight
        Layout.minimumWidth: card.implicitWidth
        Layout.minimumHeight: card.implicitHeight
        Card {
            id: card
            anchors.fill: parent
            backend: fanBackend
        }
    }
}
