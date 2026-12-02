import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

ComboBox {
    // Keep the persisted selection separate from ComboBox's internal index.
    // Replacing a translated model can reset currentIndex without changing settings.
    property int selectedIndex: 0
    function syncSelection() {
        currentIndex = selectedIndex;
    }
    onSelectedIndexChanged: Qt.callLater(syncSelection)
    onModelChanged: Qt.callLater(syncSelection)
    onCountChanged: Qt.callLater(syncSelection)
    Component.onCompleted: Qt.callLater(syncSelection)
    id: control
    implicitHeight: 46
    leftPadding: 14
    rightPadding: 38
    background: Rectangle {
        radius: 8
        color: !control.enabled ? "#151b24" : control.hovered ? "#253243" : "#1b2532"
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus ? control.Material.accent : "#364253"
        opacity: control.enabled ? 1 : 0.5
        Behavior on color { ColorAnimation { duration: 120 } }
    }
    property bool firstInFocusChain: false
    property bool lastInFocusChain: false
    implicitContentWidthPolicy: ComboBox.WidestText

    // Capture outside clicks in the overlay, including otherwise empty areas.
    // Dismissing the menu must not activate controls underneath it.
    popup.modal: true
    popup.dim: false
    popup.closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    Keys.onPressed: (event) => {
        switch (event.key) {
        case Qt.Key_Up:
            if (!popup.visible) {
                let item = nextItemInFocusChain(false);
                if (!firstInFocusChain && item)
                    item.forceActiveFocus(Qt.TabFocusReason);
                event.accepted = true;
            }
            break;
        case Qt.Key_Down:
            if (!popup.visible) {
                let item = nextItemInFocusChain();
                if (!lastInFocusChain && item)
                    item.forceActiveFocus(Qt.TabFocusReason);
                event.accepted = true;
            }
            break;
        case Qt.Key_Return:
            if (popup.visible) {
                currentIndex = highlightedIndex;
                activated(currentIndex);
                popup.close();
            } else {
                popup.open();
            }
            event.accepted = true;
            break;
        }
    }

    Keys.onReleased: (event) => {
        if (event.key == Qt.Key_Return)
            event.accepted = true;
    }
}
