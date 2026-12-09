import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The team (v0.13): every role in team.json as an org chart, grouped by
// department, with who holds it and how that agent is doing. Roles nobody
// holds are greyed: open positions. "Role ↗" opens the role's file.
Popup {
    id: root
    readonly property var team: backend.team
    anchors.centerIn: parent
    width: Math.min(1200, win.width - 40)
    height: win.height - 40
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    padding: 18
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.surface
        radius: Math.min(10, theme.radius)
        border.color: Qt.alpha(theme.foreground, 0.15)
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    onOpened: flick.contentY = 0
    // The file went away while open: nothing left to show.
    Connections {
        target: root.team
        function onChanged() { if (!root.team.available) root.close() }
    }

    // Said in the dialog when an agent has no card on the board.
    property string notice: ""
    // The card to show once the dialog has closed and given focus back
    // (doing it earlier, the returning focus scrolls the board back).
    property string pendingCard: ""
    onClosed: {
        notice = ""
        const agent = pendingCard
        pendingCard = ""
        if (agent !== "" && !win.revealCard(agent))
            win.toast(qsTr("%1's card has left the board.").arg(agent))
    }
    function escaped(text) {
        return String(text).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;")
    }
    function showCard(agent) {
        if (win.hasCard(agent)) {
            root.pendingCard = agent
            root.close()
            return
        }
        root.notice = qsTr("%1 has no card on the board (closed, or master hasn't written one yet).").arg(agent)
    }

    function statusText(status) {
        switch (status) {
        case "working": return qsTr("working")
        case "blocked": return qsTr("blocked")
        case "done": return qsTr("done")
        case "idle": return qsTr("idle")
        case "stopped": return qsTr("not running")
        case "open": return qsTr("open position")
        default: return qsTr("status unknown")
        }
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Text {
                text: qsTr("Team")
                color: theme.brightForeground
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("%1 of %n roles staffed", "", root.team.total).arg(root.team.staffed)
                color: theme.muted
                font.pixelSize: 13
                elide: Text.ElideRight
            }
            Button {
                text: qsTr("Close")
                flat: true
                font.capitalization: Font.MixedCase
                implicitHeight: 36
                onClicked: root.close()
            }
        }
        Text {
            Layout.fillWidth: true
            visible: root.notice !== ""
            text: root.notice
            textFormat: Text.PlainText
            color: theme.yellow
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: root.team.error !== ""
            text: root.team.error
            color: theme.red
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }

        Flickable {
            id: flick
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: width
            contentHeight: depts.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            Column {
                id: depts
                width: flick.width - 12
                spacing: 18
                Repeater {
                    model: root.team.departments
                    delegate: Column {
                        id: dept
                        required property var modelData
                        width: depts.width
                        spacing: 8
                        Text {
                            text: dept.modelData.dept
                            color: theme.accent
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }
                        Flow {
                            id: tiles
                            // As many tiles as fit, at least 240 px wide, filling the row.
                            readonly property int columns: Math.max(1, Math.floor((width + spacing) / (240 + spacing)))
                            readonly property real tileWidth: (width - (columns - 1) * spacing) / columns
                            width: parent.width
                            spacing: 10
                            Repeater {
                                model: dept.modelData.roles
                                delegate: Rectangle {
                                    id: tile
                                    required property var modelData
                                    // Read again on each live change, in place (the tiles aren't rebuilt).
                                    readonly property string status: root.team.liveRevision >= 0 ? root.team.statusOf(modelData.agent || "") : ""
                                    readonly property bool open: status === "open"
                                    readonly property bool hasFile: (modelData.roleFile || "") !== ""
                                    width: tiles.tileWidth
                                    height: tileColumn.implicitHeight + 20
                                    radius: Math.min(8, theme.radius)
                                    color: open ? "transparent" : theme.surfaceDark
                                    border.width: 1
                                    border.color: Qt.alpha(theme.foreground, open ? 0.18 : 0.12)
                                    opacity: open ? 0.55 : 1

                                    Column {
                                        id: tileColumn
                                        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
                                        spacing: 6
                                        Row {
                                            width: parent.width
                                            spacing: 8
                                            Text {
                                                id: emojiText
                                                text: tile.modelData.emoji || "•"
                                                font.pixelSize: 20
                                            }
                                            Text {
                                                width: parent.width - emojiText.width - 8
                                                anchors.verticalCenter: emojiText.verticalCenter
                                                text: tile.modelData.title
                                                color: theme.brightForeground
                                                font.pixelSize: 14
                                                font.weight: Font.Medium
                                                wrapMode: Text.Wrap
                                                maximumLineCount: 2
                                                elide: Text.ElideRight
                                            }
                                        }
                                        RowLayout {
                                            width: parent.width
                                            spacing: 6
                                            StatusDot {
                                                visible: !tile.open
                                                status: tile.status === "stopped" ? "gone" : tile.status
                                                size: 9
                                                Layout.alignment: Qt.AlignVCenter
                                            }
                                            Text {
                                                id: agentText
                                                Layout.fillWidth: true
                                                // The agent's name finds its card on the board.
                                                text: tile.open ? root.statusText("open")
                                                                : "<a href=\"card\">" + root.escaped(tile.modelData.agent) + "</a> · " + root.statusText(tile.status)
                                                textFormat: tile.open ? Text.PlainText : Text.StyledText
                                                linkColor: theme.accent
                                                color: tile.open ? theme.muted : theme.foreground
                                                font.pixelSize: 12
                                                font.italic: tile.open
                                                elide: Text.ElideRight
                                                onLinkActivated: root.showCard(tile.modelData.agent)
                                                HoverHandler { id: agentHover; cursorShape: parent.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor }
                                                ToolTip.visible: agentHover.hovered && !tile.open && agentText.hoveredLink !== ""
                                                ToolTip.text: qsTr("Show %1's card on the board").arg(root.escaped(tile.modelData.agent || ""))
                                            }
                                            Button {
                                                visible: tile.hasFile
                                                text: qsTr("Role ↗")
                                                flat: true
                                                font.pixelSize: 12
                                                font.capitalization: Font.MixedCase
                                                implicitHeight: 30
                                                topInset: 0; bottomInset: 0
                                                Accessible.name: qsTr("Open the role file of %1").arg(tile.modelData.title)
                                                ToolTip.visible: hovered
                                                ToolTip.text: tile.modelData.roleFile
                                                onClicked: backend.openLink(tile.modelData.roleFile, "file")
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
