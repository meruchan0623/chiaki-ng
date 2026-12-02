import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import QtQuick.Controls.Material

import org.streetpea.chiaking

Control {
    id: boost
    property alias slider: strength
    signal dismissRequested()

    leftPadding: 12
    rightPadding: 12
    topPadding: 4
    bottomPadding: 4
    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding
    Material.theme: Material.Dark

    background: Rectangle {
        color: "#ed262626"
        radius: 6
    }

    contentItem: RowLayout {
        spacing: 10

        Label {
            text: qsTr("Mini-LED Shadow Boost")
        }

        Slider {
            id: strength
            Layout.preferredWidth: 160
            from: 0
            to: 100
            stepSize: 5
            value: Chiaki.settings.displayShadowBoost
            Accessible.name: qsTr("Mini-LED Shadow Boost")
            onMoved: Chiaki.settings.displayShadowBoost = value
            Keys.onEscapePressed: boost.dismissRequested()
            Keys.onMenuPressed: boost.dismissRequested()
        }

        Label {
            Layout.minimumWidth: 36
            text: strength.value === 0 ? qsTr("Off") : qsTr("%1%").arg(strength.value)
        }
    }
}
