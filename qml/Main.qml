import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1280
    height: 820
    minimumWidth: OTheme.mobile ? 0 : 720
    minimumHeight: OTheme.mobile ? 0 : 540
    visible: true
    title: backend.hasTrack ? backend.title + " — Orpheus" : "Orpheus"
    color: OTheme.bg
    font.family: OTheme.font
    font.pixelSize: 14

    // Palette sombre pour les contrôles standard (menus, info-bulles, listes déroulantes).
    palette {
        window: OTheme.panel2
        windowText: OTheme.text
        base: OTheme.panel2
        alternateBase: OTheme.panel
        text: OTheme.text
        button: OTheme.panel2
        buttonText: OTheme.text
        highlight: OTheme.accentStrong
        highlightedText: "white"
        toolTipBase: "#2a2a38"
        toolTipText: OTheme.text
        mid: OTheme.border
        dark: OTheme.border
        light: OTheme.hover
        midlight: OTheme.hover
        placeholderText: OTheme.muted
    }

    property string view: "search"
    property var playlistId: 0
    property string previousView: "search"
    property var previousPlaylistId: 0

    // Boutons « Paroles » et « File d'attente » : ouvrent la vue, ou reviennent à la précédente.
    readonly property var overlayViews: ["lyrics", "queue"]
    function toggleView(v) {
        if (view === v)
            navigate(previousView, previousPlaylistId)
        else
            navigate(v, 0)
    }

    function navigate(v, id) {
        if (overlayViews.includes(v) && !overlayViews.includes(view)) {
            previousView = view
            previousPlaylistId = playlistId
        }
        if (v === "playlist")
            backend.openPlaylist(id)
        playlistId = id
        view = v
        if (drawer.item)
            drawer.item.close()
        // Sur téléphone, pas de clavier qui s'ouvre tout seul.
        if (v === "search" && !OTheme.mobile)
            Qt.callLater(searchView.focusSearch)
    }

    // Android, bouton Retour : ferme le tiroir, revient à la recherche, puis passe en
    // arrière-plan si la musique joue (quitter l'arrêterait).
    onClosing: (close) => {
        if (!OTheme.mobile)
            return
        if (styleDialog.opened) {
            close.accepted = false
            styleDialog.reject()
        } else if (nameDialog.opened) {
            close.accepted = false
            nameDialog.reject()
        } else if (deleteDialog.opened) {
            close.accepted = false
            deleteDialog.reject()
        } else if (player.expanded) {
            close.accepted = false
            player.collapse()
        } else if (drawer.item && drawer.item.opened) {
            close.accepted = false
            drawer.item.close()
        } else if (view !== "search") {
            close.accepted = false
            navigate("search", 0)
        } else if (backend.hasTrack && !backend.paused) {
            close.accepted = false
            backend.moveTaskToBack()
        }
    }

    // ---------- Téléphone : barre du haut et tiroir ----------
    header: ToolBar {
        visible: OTheme.mobile
        height: visible ? 52 : 0
        background: Rectangle { color: OTheme.panel }
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 4
            anchors.rightMargin: 12
            spacing: 6
            IconButton { iconName: "menu"; iconSize: 22; tip: "Menu"; onClicked: drawer.item.open() }
            Image { source: OTheme.icon("orpheus"); sourceSize: Qt.size(48, 48)
                    Layout.preferredWidth: 24; Layout.preferredHeight: 24 }
            Text { text: "Orpheus"; color: OTheme.text; font.pixelSize: 18; font.weight: Font.DemiBold; Layout.fillWidth: true }
        }
    }
    Loader {
        id: drawer
        active: OTheme.mobile
        sourceComponent: Drawer {
            width: Math.min(300, win.width * 0.85)
            height: win.height
            background: Rectangle { color: OTheme.panel }
            Sidebar {
                anchors.fill: parent
                view: win.view
                playlistId: win.playlistId
                onNavigate: (v, id) => win.navigate(v, id)
                onNewPlaylist: { drawer.item.close(); win.askNewPlaylist("", -1) }
            }
        }
    }

    // ---------- Dialogues ----------
    property string pendingList: ""
    property int pendingRow: -1
    property var renameId: 0

    function askNewPlaylist(list, row) {
        pendingList = list || ""
        pendingRow = row === undefined ? -1 : row
        renameId = 0
        nameDialog.title = "Nouvelle playlist"
        nameField.text = ""
        nameDialog.open()
    }
    function askRename(id, name) {
        renameId = id
        nameDialog.title = "Renommer la playlist"
        nameField.text = name
        nameDialog.open()
    }
    function askDelete(id, name) {
        deleteDialog.playlistId = id
        deleteDialog.name = name
        deleteDialog.open()
    }
    function askEditStyles(trackId, title, artist, currentStyles) {
        styleDialog.trackId = trackId
        styleDialog.trackTitle = title || ""
        styleDialog.trackArtist = artist || ""
        styleDialog.selectedStyles = currentStyles ? currentStyles.slice() : []
        customStyleField.text = ""
        styleDialog.open()
    }

    Dialog {
        id: nameDialog
        anchors.centerIn: parent
        modal: true
        width: Math.min(380, win.width - 32)
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: nameField.forceActiveFocus()
        background: Rectangle { radius: 12; color: OTheme.panel2; border.color: OTheme.border }
        header: Text { text: nameDialog.title; color: OTheme.text; font.pixelSize: 17; font.weight: Font.DemiBold; padding: 18; bottomPadding: 0 }
        TextField {
            id: nameField
            width: parent.width
            placeholderText: "Nom de la playlist"
            color: OTheme.text
            selectByMouse: true
            onAccepted: nameDialog.accept()
            background: Rectangle { radius: 8; color: OTheme.panel; border.color: nameField.activeFocus ? OTheme.accent : OTheme.border }
        }
        onAccepted: {
            if (nameField.text.trim() === "") return
            if (win.renameId) {
                backend.renamePlaylist(win.renameId, nameField.text)
                backend.openPlaylist(win.renameId)
            } else {
                const id = backend.createPlaylist(nameField.text, win.pendingList, win.pendingRow)
                if (id && win.pendingRow < 0) win.navigate("playlist", id)
            }
        }
    }

    Dialog {
        id: deleteDialog
        property var playlistId: 0
        property string name
        anchors.centerIn: parent
        modal: true
        width: Math.min(400, win.width - 32)
        standardButtons: Dialog.Yes | Dialog.No
        background: Rectangle { radius: 12; color: OTheme.panel2; border.color: OTheme.border }
        header: Text { text: "Supprimer la playlist ?"; color: OTheme.text; font.pixelSize: 17; font.weight: Font.DemiBold; padding: 18; bottomPadding: 0 }
        Text {
            width: parent.width
            text: "« " + deleteDialog.name + " » sera supprimée. Les fichiers restent dans le cache local."
            color: OTheme.muted
            wrapMode: Text.WordWrap
        }
        onAccepted: { backend.deletePlaylist(playlistId); win.navigate("search", 0) }
    }

    Dialog {
        id: styleDialog
        property var trackId: 0
        property string trackTitle: ""
        property string trackArtist: ""
        property var selectedStyles: []
        readonly property var displayedStyles: {
            const list = backend.allStyles.slice()
            for (let i = 0; i < selectedStyles.length; ++i) {
                const s = selectedStyles[i]
                if (!list.some(x => x.toLowerCase() === s.toLowerCase()))
                    list.push(s)
            }
            return list
        }
        function isSelected(style) {
            return selectedStyles.some(s => s.toLowerCase() === style.toLowerCase())
        }
        function toggleStyle(style) {
            const next = selectedStyles.slice()
            const idx = next.findIndex(s => s.toLowerCase() === style.toLowerCase())
            if (idx >= 0)
                next.splice(idx, 1)
            else
                next.push(style)
            selectedStyles = next
        }
        function addCustomStyle() {
            const clean = customStyleField.text.trim()
            if (clean === "") return
            if (!isSelected(clean)) {
                const next = selectedStyles.slice()
                next.push(clean)
                selectedStyles = next
            }
            customStyleField.text = ""
        }
        function syncFromBackend() {
            if (trackId > 0)
                selectedStyles = backend.trackStyles(trackId)
        }
        anchors.centerIn: parent
        modal: true
        width: Math.min(540, win.width - 32)
        standardButtons: Dialog.Ok | Dialog.Cancel
        background: Rectangle { radius: 12; color: OTheme.panel2; border.color: OTheme.border }
        header: ColumnLayout {
            spacing: 2
            Text {
                text: "Styles / Tags"
                color: OTheme.text; font.pixelSize: 17; font.weight: Font.DemiBold
                Layout.leftMargin: 18; Layout.rightMargin: 18; Layout.topMargin: 18
            }
            Text {
                text: styleDialog.trackTitle + (styleDialog.trackArtist ? " — " + styleDialog.trackArtist : "")
                color: OTheme.muted; font.pixelSize: 12; elide: Text.ElideRight
                Layout.fillWidth: true; Layout.leftMargin: 18; Layout.rightMargin: 18
            }
        }
        ColumnLayout {
            width: parent.width
            spacing: 12
            Flickable {
                id: styleChipsFlick
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(240, Math.max(120, win.height * 0.35))
                contentWidth: width
                contentHeight: styleChipsFlow.implicitHeight
                flickableDirection: Flickable.VerticalFlick
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                Flow {
                    id: styleChipsFlow
                    width: styleChipsFlick.width
                    spacing: 6
                    Repeater {
                        model: styleDialog.displayedStyles
                        delegate: PillButton {
                            required property string modelData
                            implicitHeight: 30
                            text: modelData
                            checked: styleDialog.isSelected(modelData)
                            onClicked: styleDialog.toggleStyle(modelData)
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                TextField {
                    id: customStyleField
                    Layout.fillWidth: true
                    implicitHeight: 34
                    placeholderText: "Style personnalisé (ex. Super motivante)"
                    placeholderTextColor: OTheme.muted
                    color: OTheme.text
                    selectByMouse: true
                    onAccepted: styleDialog.addCustomStyle()
                    background: Rectangle {
                        radius: 8; color: OTheme.panel
                        border.color: customStyleField.activeFocus ? OTheme.accent : OTheme.border
                    }
                }
                PillButton { text: "Ajouter"; implicitHeight: 34; onClicked: styleDialog.addCustomStyle() }
            }
            RowLayout {
                Layout.fillWidth: true
                PillButton {
                    text: "Auto-détecter"
                    iconName: "sync"
                    implicitHeight: 34
                    onClicked: backend.detectTrackStyles(styleDialog.trackId)
                }
            }
        }
        onAccepted: backend.setTrackStyles(styleDialog.trackId, styleDialog.selectedStyles)
    }

    // ---------- Raccourcis ----------
    Shortcut { sequence: "Ctrl+K"; onActivated: win.navigate("search", 0) }
    // Dans une playlist ou la file d'attente, Ctrl+F cherche dedans ; ailleurs, recherche en ligne.
    Shortcut {
        sequences: ["Ctrl+F"]
        onActivated: win.view === "playlist" ? playlistView.focusFilter()
                   : win.view === "queue" ? queueView.focusFilter() : win.navigate("search", 0)
    }
    // Les raccourcis à une touche ne s'appliquent pas pendant la saisie de texte.
    readonly property bool typing: activeFocusItem instanceof TextInput || activeFocusItem instanceof TextEdit
    Shortcut { sequence: "Space"; enabled: !win.typing; onActivated: backend.togglePlay() }
    Shortcut { sequence: "Media Play"; enabled: !mprisActive; onActivated: backend.togglePlay() }
    Shortcut { sequence: "Media Next"; enabled: !mprisActive; onActivated: backend.next() }
    Shortcut { sequence: "Media Previous"; enabled: !mprisActive; onActivated: backend.prev() }
    Shortcut { sequence: "Shift+Right"; enabled: !win.typing; onActivated: backend.next() }
    Shortcut { sequence: "Shift+Left"; enabled: !win.typing; onActivated: backend.prev() }
    Shortcut { sequence: "Right"; enabled: !win.typing; onActivated: backend.seekRelative(10) }
    Shortcut { sequence: "Left"; enabled: !win.typing; onActivated: backend.seekRelative(-10) }
    Shortcut { sequence: "Up"; enabled: !win.typing; onActivated: backend.setVolume(backend.volume + 5) }
    Shortcut { sequence: "Down"; enabled: !win.typing; onActivated: backend.setVolume(backend.volume - 5) }
    Shortcut { sequence: "S"; enabled: !win.typing; onActivated: backend.toggleShuffle() }
    Shortcut { sequence: "R"; enabled: !win.typing; onActivated: backend.cycleRepeat() }
    Shortcut { sequence: "L"; enabled: !win.typing; onActivated: win.toggleView("lyrics") }

    // ---------- Disposition ----------
    RowLayout {
        anchors.fill: parent
        anchors.bottomMargin: player.height
        spacing: 0

        Sidebar {
            visible: !OTheme.mobile
            Layout.preferredWidth: win.width < 920 ? 210 : 250
            Layout.fillHeight: true
            view: win.view
            playlistId: win.playlistId
            onNavigate: (v, id) => win.navigate(v, id)
            onNewPlaylist: win.askNewPlaylist("", -1)
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: OTheme.mobile ? 12 : (win.width < 920 ? 18 : 28)
            Layout.bottomMargin: 8
            currentIndex: ["search", "playlist", "queue", "import", "settings", "lyrics", "stats", "jam", "updates"].indexOf(win.view)

            SearchView { id: searchView }
            PlaylistView { id: playlistView }
            QueueView { id: queueView }
            ImportView {
                onOpenSettings: win.navigate("settings", 0)
                onOpenPlaylist: (id) => win.navigate("playlist", id)
            }
            SettingsView {}
            LyricsView {}
            StatsView {}
            JamView {}
            UpdatesView {}
        }
    }

    PlayerBar {
        id: player
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: OTheme.mobile ? 112 : 92
        view: win.view
        onToggleView: (v) => win.toggleView(v)
    }

    Toasts {
        id: toasts
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: player.top
        anchors.bottomMargin: 16
        width: parent.width
        z: 10
    }

    Connections {
        target: backend
        function onToast(message, error) { toasts.show(message, error) }
        function onStylesCatalogChanged() {
            if (styleDialog.opened && styleDialog.trackId > 0)
                styleDialog.syncFromBackend()
        }
    }
}
