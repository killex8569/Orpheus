import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    readonly property bool filtering: filterField.text.trim() !== ""
    function focusFilter() { filterField.focusAll() }

    ColumnLayout {
        anchors.fill: parent
        spacing: 14
        RowLayout {
            Layout.fillWidth: true
            ColumnLayout {
                spacing: 2
                Layout.fillWidth: true
                Text { text: "File d'attente"; color: OTheme.text; font.pixelSize: 28; font.weight: Font.Bold }
                Text { text: backend.queueModel.count + (root.filtering ? " résultat" + (backend.queueModel.count > 1 ? "s" : "") : " morceaux"); color: OTheme.muted; font.pixelSize: 14 }
            }
            PillButton { text: "Vider la file"; iconName: "trash"; onClicked: backend.clearQueue() }
        }
        FilterField {
            id: filterField
            visible: backend.queueModel.count > 0 || root.filtering
            Layout.fillWidth: true
            Layout.maximumWidth: OTheme.mobile ? -1 : 360
            placeholderText: "Rechercher dans la file d'attente"
            onFilterRequested: (text) => backend.filterQueue(text)
        }
        TrackList {
            Layout.fillWidth: true
            Layout.fillHeight: true
            listName: "queue"
            editable: !root.filtering  // liste filtrée : positions ambiguës
            model: backend.queueModel
            emptyText: root.filtering ? "Aucun morceau ne correspond à « " + filterField.text.trim() + " »."
                                      : "La file est vide. Lancez un morceau ou une playlist."
        }
    }
}
