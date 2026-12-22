import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Sessions to go back to, on the left: herdr workspaces with no agent running,
// each with the Claude sessions that can be resumed there (PROTOCOL.md 7), and
// the sessions closed from a card (6.3). Collapsed it is a thin strip with a
// count.
// Open/closed and width are remembered with the drafts.
Rectangle {
    id: panel
    readonly property var sessions: backend.closedSessions
    readonly property var idle: backend.idleWorkspaces
    property bool open: backend.draft("ui#panelOpen") === "1"
    property int panelWidth: Math.max(220, Math.min(520, parseInt(backend.draft("ui#panelWidth")) || 300))

    function toggle() {
        open = !open
        backend.setDraft("ui#panelOpen", open ? "1" : "0")
    }

    implicitWidth: open ? panelWidth : 44
    color: theme.surfaceDark
    clip: true
    Material.roundedScale: theme.radius

    function when(iso) {
        if (!iso) return ""
        const d = new Date(iso)
        if (isNaN(d.getTime())) return iso
        return d.toDateString() === new Date().toDateString()
               ? Qt.formatTime(d, Qt.locale().timeFormat(Locale.ShortFormat))
               : Qt.formatDateTime(d, Qt.locale().dateTimeFormat(Locale.ShortFormat))
    }

    // Collapsed: a button and the count.
    Column {
        visible: !panel.open
        anchors.horizontalCenter: parent.horizontalCenter
        y: 12
        spacing: 8
        ChoiceButton {
            text: "›"
            implicitWidth: 32
            implicitHeight: 32
            onClicked: panel.toggle()
            ToolTip.visible: hovered
            ToolTip.text: qsTr("Idle workspaces and closed sessions (Ctrl+B)")
        }
        Rectangle {
            visible: panel.sessions.length + panel.idle.length > 0
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.max(22, countText.implicitWidth + 10)
            height: 22
            radius: 11
            color: Qt.alpha(theme.foreground, 0.16)
            Text {
                id: countText
                anchors.centerIn: parent
                text: panel.sessions.length + panel.idle.length
                color: theme.brightForeground
                font.pixelSize: 12
                font.weight: Font.Bold
            }
        }
    }

    // Expanded: idle workspaces (section 7), then closed sessions (section 6).
    ColumnLayout {
        visible: panel.open
        anchors.fill: parent
        anchors.margins: 12
        anchors.rightMargin: 16
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: qsTr("Sessions")
                color: theme.brightForeground
                font.pixelSize: 15
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            ChoiceButton {
                text: "‹"
                implicitWidth: 32
                implicitHeight: 30
                onClicked: panel.toggle()
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Hide (Ctrl+B)")
            }
        }

        Flickable {
            id: scroller
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: width
            contentHeight: sections.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            ColumnLayout {
                id: sections
                width: scroller.width
                spacing: 8

                SectionTitle {
                    text: qsTr("Idle workspaces")
                    count: panel.idle.length
                }
                Text {
                    visible: panel.idle.length === 0
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: backend.herdrAvailable ? qsTr("Every herdr workspace has an agent running.")
                                                 : qsTr("herdr isn't reachable.")
                    color: theme.muted
                    font.pixelSize: 12
                }
                Repeater {
                    model: panel.idle
                    delegate: IdleWorkspaceEntry {
                        required property var modelData
                        Layout.fillWidth: true
                        workspace: modelData
                        when: panel.when
                    }
                }

                // Cards of agents that weren't running (section 29).
                SectionTitle {
                    visible: backend.dismissedCards.length > 0
                    Layout.topMargin: 10
                    text: qsTr("Dismissed cards")
                    count: backend.dismissedCards.length
                }
                Repeater {
                    model: backend.dismissedCards
                    delegate: Rectangle {
                        id: gone
                        required property var modelData
                        Layout.fillWidth: true
                        implicitHeight: goneRow.implicitHeight + 16
                        radius: Math.min(6, theme.radius)
                        color: Qt.alpha(theme.foreground, 0.05)
                        border.width: 1
                        border.color: Qt.alpha(theme.foreground, 0.10)
                        RowLayout {
                            id: goneRow
                            x: 10
                            y: 8
                            width: parent.width - 20
                            spacing: 6
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Text {
                                    Layout.fillWidth: true
                                    text: backend.labelsRevision >= 0 ? backend.titleOf(gone.modelData.agent, gone.modelData.label || gone.modelData.agent) : ""
                                    color: theme.brightForeground
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                                Text {
                                    Layout.fillWidth: true
                                    visible: text !== ""
                                    text: gone.modelData.headline || gone.modelData.topic || ""
                                    color: theme.muted
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                            }
                            ChoiceButton {
                                text: qsTr("Show again")
                                implicitHeight: 24
                                onClicked: backend.restoreCard(gone.modelData.agent)
                            }
                        }
                    }
                }

                SectionTitle {
                    Layout.topMargin: 10
                    text: qsTr("Closed sessions")
                    count: panel.sessions.length
                }
                Text {
                    visible: panel.sessions.length === 0
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Nothing here. Close a card with ✕ and its session waits here, ready to resume.")
                    color: theme.muted
                    font.pixelSize: 12
                }
                Repeater {
                    model: panel.sessions
                    delegate: Rectangle {
                        id: entry
                        required property var modelData
                        readonly property bool busy: modelData.busy !== ""
                        Layout.fillWidth: true
                        implicitHeight: entryColumn.implicitHeight + 20
                        radius: Math.min(6, theme.radius)
                        color: hover.hovered && !busy ? Qt.alpha(theme.foreground, 0.10) : Qt.alpha(theme.foreground, 0.05)
                        border.width: 1
                        border.color: entry.modelData.error ? theme.red : Qt.alpha(theme.foreground, 0.10)
                        opacity: busy ? 0.7 : 1

                        HoverHandler { id: hover; cursorShape: entry.busy ? Qt.BusyCursor : Qt.PointingHandCursor }
                        TapHandler {
                            enabled: !entry.busy
                            // Not on the bottom row: "Start fresh" is there,
                            // and one tap must not also resume.
                            onTapped: point => {
                                if (point.position.y < entryColumn.y + freshRow.y)
                                    backend.resumeSession(entry.modelData.sessionId)
                            }
                        }
                        ToolTip.visible: hover.hovered && !busy
                        ToolTip.delay: 600
                        ToolTip.text: qsTr("Resume %1 in a new workspace (%2)").arg(modelData.agent).arg(modelData.cwd)

                        ColumnLayout {
                            id: entryColumn
                            x: 10
                            y: 10
                            width: parent.width - 20
                            spacing: 3
                            RowLayout {
                                Layout.fillWidth: true
                                Text {
                                    Layout.fillWidth: true
                                    text: backend.labelsRevision >= 0 ? backend.titleOf(entry.modelData.agent, entry.modelData.label) : entry.modelData.label
                                    color: theme.brightForeground
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                                Text {
                                    text: entry.busy ? qsTr("Starting…") : panel.when(entry.modelData.closedAt)
                                    color: entry.busy ? theme.accent : theme.muted
                                    font.pixelSize: 11
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: text !== ""
                                text: entry.modelData.topic || ""
                                color: theme.muted
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: text !== ""
                                text: entry.modelData.headline || ""
                                color: theme.foreground
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                                maximumLineCount: 2
                                elide: Text.ElideRight
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: text !== ""
                                text: entry.modelData.error || ""
                                color: theme.red
                                font.pixelSize: 11
                                wrapMode: Text.Wrap
                            }
                            RowLayout {
                                id: freshRow
                                Layout.fillWidth: true
                                Text {
                                    Layout.fillWidth: true
                                    text: entry.modelData.done ? qsTr("Its task is done.") : ""
                                    color: theme.green
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                }
                                ChoiceButton {
                                    id: freshButton
                                    text: qsTr("Start fresh")
                                    implicitHeight: 24
                                    enabled: !entry.busy
                                    ToolTip.visible: hovered
                                    ToolTip.text: qsTr("Start %1 with a new conversation (the old one is kept)").arg(entry.modelData.agent)
                                    onClicked: backend.startFreshSession(entry.modelData.sessionId)
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Drag the right edge to resize.
    Rectangle {
        visible: panel.open
        anchors.right: parent.right
        width: 4
        height: parent.height
        color: resize.containsMouse || resize.pressed ? theme.accent : Qt.alpha(theme.foreground, 0.08)
        MouseArea {
            id: resize
            anchors.fill: parent
            anchors.margins: -3
            hoverEnabled: true
            cursorShape: Qt.SizeHorCursor
            preventStealing: true
            property real startX
            property int startWidth
            onPressed: mouse => { startX = mapToItem(null, mouse.x, 0).x; startWidth = panel.panelWidth }
            onPositionChanged: mouse => {
                if (!pressed) return
                const x = mapToItem(null, mouse.x, 0).x
                panel.panelWidth = Math.max(220, Math.min(520, startWidth + x - startX))
            }
            onReleased: backend.setDraft("ui#panelWidth", String(panel.panelWidth))
        }
    }
}
