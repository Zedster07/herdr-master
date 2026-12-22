import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One card per project (PROTOCOL.md 30); Open board shows its agents' cards.
Flickable {
    id: view
    clip: true
    contentHeight: column.implicitHeight
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

    ColumnLayout {
        id: column
        width: view.width
        spacing: 14

        Repeater {
            model: backend.projects.list
            delegate: Rectangle {
                id: card
                required property var modelData
                // Re-read when herdr's agents or a card change.
                readonly property var counts: backend.liveRevision >= 0 ? backend.agentCountsOf(modelData.id) : ({})
                readonly property int waiting: backend.cards.openTotal >= 0 ? backend.projectOpen(modelData.id) : 0
                readonly property string masterStatus: backend.liveRevision >= 0 ? backend.statusOf(modelData.master) : "unknown"
                Layout.fillWidth: true
                Layout.maximumWidth: 720
                implicitHeight: body.implicitHeight + 32
                radius: Math.min(10, theme.radius)
                color: theme.surface
                border.width: 1
                border.color: Qt.alpha(theme.foreground, 0.12)

                ColumnLayout {
                    id: body
                    x: 16
                    y: 16
                    width: parent.width - 32
                    spacing: 8
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Text {
                            Layout.fillWidth: true
                            text: (card.modelData.emoji ? card.modelData.emoji + " " : "") + card.modelData.name
                            color: theme.brightForeground
                            font.pixelSize: 18
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }
                        ChoiceButton {
                            text: qsTr("Open board")
                            implicitHeight: 28
                            onClicked: win.showProject(card.modelData.id)
                        }
                    }
                    Text {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("%1: %2").arg(card.modelData.master).arg(win.masterText(card.masterStatus))
                        color: theme.foreground
                        font.pixelSize: 13
                    }
                    Text {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: backend.herdrAvailable
                              ? qsTr("Agents: %1 working · %2 blocked · %3 idle")
                                    .arg(card.counts.working).arg(card.counts.blocked).arg(card.counts.idle)
                              : qsTr("Agents: herdr isn't reachable")
                        color: card.counts.blocked > 0 ? theme.red : theme.foreground
                        font.pixelSize: 13
                    }
                    Text {
                        text: card.waiting > 0 ? qsTr("%n questions wait for you", "", card.waiting)
                                               : qsTr("No question waits for you")
                        color: card.waiting > 0 ? theme.accent : theme.muted
                        font.pixelSize: 13
                        font.weight: card.waiting > 0 ? Font.Medium : Font.Normal
                    }
                    Flow {
                        Layout.fillWidth: true
                        visible: card.modelData.links.length > 0
                        spacing: 8
                        Repeater {
                            model: card.modelData.links
                            delegate: ChoiceButton {
                                required property var modelData
                                text: modelData.text
                                implicitHeight: 28
                                ToolTip.visible: hovered
                                ToolTip.text: modelData.url
                                onClicked: backend.openLink(modelData.url, "url", false)
                            }
                        }
                    }
                    Text {
                        visible: text !== ""
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        textFormat: Text.PlainText
                        text: card.modelData.note
                        color: theme.muted
                        font.pixelSize: 12
                    }
                }
            }
        }
    }
}
