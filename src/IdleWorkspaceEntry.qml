import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One idle herdr workspace. Expanded, it lists the Claude sessions that can be
// resumed in it, newest first, after a "New session here" row (PROTOCOL.md 7).
Rectangle {
    id: root
    property var workspace: ({})
    property var when: iso => iso
    property bool expanded: false
    property int limit: 8
    readonly property var listing: expanded && backend.workspacesRevision >= 0
                                   ? backend.workspaceSessions(workspace.id, limit) : ({})
    readonly property bool anyBusy: (workspace.busy || "") !== ""

    implicitHeight: column.implicitHeight + 16
    radius: Math.min(6, theme.radius)
    color: Qt.alpha(theme.foreground, expanded ? 0.07 : 0.04)
    border.width: 1
    border.color: Qt.alpha(theme.foreground, 0.10)
    Material.roundedScale: theme.radius

    function home(path) {
        const h = backend.homePath
        return path && h && path.startsWith(h) ? "~" + path.slice(h.length) : (path || "")
    }

    ColumnLayout {
        id: column
        x: 8
        y: 8
        width: parent.width - 16
        spacing: 4

        // The workspace: click to open or close its sessions.
        Item {
            Layout.fillWidth: true
            implicitHeight: header.implicitHeight + 4
            HoverHandler { id: headerHover; cursorShape: Qt.PointingHandCursor }
            TapHandler {
                onTapped: {
                    root.expanded = !root.expanded
                    if (root.expanded)
                        backend.refreshOpenSessions()
                }
            }
            RowLayout {
                id: header
                width: parent.width
                y: 2
                spacing: 6
                Text {
                    text: "›"
                    rotation: root.expanded ? 90 : 0
                    color: theme.muted
                    font.pixelSize: 16
                    font.weight: Font.Bold
                    Layout.preferredWidth: 10
                    horizontalAlignment: Text.AlignHCenter
                    Behavior on rotation { NumberAnimation { duration: 100 } }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1
                    Text {
                        Layout.fillWidth: true
                        text: root.workspace.label
                        color: headerHover.hovered ? theme.accent : theme.brightForeground
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }
                    Text {
                        Layout.fillWidth: true
                        text: (root.workspace.folders || []).map(root.home).join(" · ")
                        color: theme.muted
                        font.pixelSize: 11
                        elide: Text.ElideMiddle
                    }
                }
                Text {
                    visible: root.anyBusy
                    text: qsTr("Starting…")
                    color: theme.accent
                    font.pixelSize: 11
                }
            }
        }

        // New session, then the resumable ones.
        ColumnLayout {
            visible: root.expanded
            Layout.fillWidth: true
            Layout.leftMargin: 14
            spacing: 2

            SessionRow {
                Layout.fillWidth: true
                title: qsTr("＋ New session here")
                detail: root.home(root.listing.home)
                busy: root.listing.newBusy === true
                error: root.listing.newError || ""
                enabled: !root.anyBusy
                strong: true
                onActivated: backend.startSession(root.workspace.id, "")
            }
            Repeater {
                model: root.listing.items || []
                delegate: SessionRow {
                    required property var modelData
                    Layout.fillWidth: true
                    title: modelData.title || qsTr("Untitled session")
                    detail: root.when(modelData.modified) + " · " + root.home(modelData.folder)
                    busy: modelData.busy
                    error: modelData.error || ""
                    enabled: !root.anyBusy
                    tip: qsTr("Resume %1 here").arg(modelData.sessionId)
                    onActivated: backend.startSession(root.workspace.id, modelData.sessionId)
                }
            }
            Text {
                visible: root.expanded && (root.listing.total || 0) === 0
                Layout.fillWidth: true
                Layout.topMargin: 2
                text: qsTr("No Claude sessions to resume in these folders.")
                color: theme.muted
                font.pixelSize: 11
                wrapMode: Text.Wrap
            }
            Text {
                visible: (root.listing.total || 0) > (root.listing.items || []).length
                Layout.topMargin: 2
                text: qsTr("Show more (%1 left)").arg((root.listing.total || 0) - (root.listing.items || []).length)
                color: theme.accent
                font.pixelSize: 12
                HoverHandler { cursorShape: Qt.PointingHandCursor }
                TapHandler { onTapped: root.limit += 8 }
            }
        }
    }
}
