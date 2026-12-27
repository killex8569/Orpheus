import QtQuick
import QtQuick.Controls

// Champ de recherche dans une liste déjà affichée (playlist, file d'attente).
TextField {
    id: root
    signal filterRequested(string text)
    function focusAll() { forceActiveFocus(); selectAll() }

    implicitHeight: 38
    placeholderTextColor: OTheme.muted
    color: OTheme.text
    font.pixelSize: 14
    leftPadding: 40
    rightPadding: clearBtn.visible ? 36 : 12
    selectByMouse: true
    onTextChanged: timer.restart()
    onAccepted: filterRequested(text)
    Keys.onEscapePressed: { text = ""; filterRequested(""); focus = false }
    background: Rectangle {
        radius: 19
        color: OTheme.panel2
        border.color: root.activeFocus ? OTheme.accent : OTheme.border
        Icon { iconName: "search"; size: 16; color: OTheme.muted; anchors.verticalCenter: parent.verticalCenter; x: 14 }
    }
    IconButton {
        id: clearBtn
        visible: root.text !== ""
        iconName: "close"; iconSize: 14; tip: "Effacer"
        anchors.right: parent.right; anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        onClicked: { root.text = ""; root.filterRequested("") }
    }
    // Petite attente : la liste n'est pas recalculée à chaque lettre.
    Timer { id: timer; interval: 150; onTriggered: root.filterRequested(root.text) }
}
