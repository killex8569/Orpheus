import QtQuick
import QtQuick.Controls

// Bouton rond à icône, avec info-bulle.
AbstractButton {
    id: root
    property string iconName
    property int iconSize: 18
    property color color: OTheme.muted
    property color activeColor: OTheme.text
    property bool active: false
    property string tip

    // Téléphone : zone d'appui plus large que le rond dessiné.
    implicitWidth: OTheme.mobile ? Math.max(44, iconSize + 16) : iconSize + 16
    implicitHeight: OTheme.mobile ? Math.max(48, iconSize + 16) : iconSize + 16
    Accessible.role: Accessible.Button
    Accessible.name: tip
    hoverEnabled: true
    focusPolicy: Qt.NoFocus

    background: Item {
        Rectangle {
            anchors.centerIn: parent
            width: root.iconSize + 16
            height: width
            radius: width / 2
            color: root.down ? OTheme.border : root.hovered ? OTheme.hover : "transparent"
            Behavior on color { ColorAnimation { duration: 100 } }
        }
    }
    contentItem: Item {
        Icon {
            anchors.centerIn: parent
            iconName: root.iconName
            size: root.iconSize
            color: root.active ? OTheme.accent : (root.hovered ? root.activeColor : root.color)
        }
    }
    ToolTip.visible: tip !== "" && hovered && !OTheme.mobile
    ToolTip.text: tip
    ToolTip.delay: 600
}
