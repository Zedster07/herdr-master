import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Peek (v0.9): an agent's last ~40 terminal lines, read-only, read again
// every two seconds while the drawer is open.
Drawer {
    id: root
    property string label
    edge: Qt.RightEdge
    // Opened only from a card's Peek, never by a drag from the window's edge.
    interactive: false
    width: Math.min(760, win.width * 0.62)
    height: win.height
    Material.roundedScale: theme.radius
    background: Rectangle { color: theme.surfaceDark; border.color: Qt.alpha(theme.foreground, 0.12) }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.45) }
    onClosed: backend.screens.closePeek()

    function show(agent, label) {
        root.label = label || agent
        backend.screens.openPeek(agent)
        open()
    }

    contentItem: ColumnLayout {
        spacing: 8
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 12
            spacing: 10
            Text {
                Layout.fillWidth: true
                text: qsTr("Peek: %1").arg(root.label)
                color: theme.brightForeground
                font.pixelSize: 15
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            Text {
                // herdr gives the history only while the agent is idle.
                text: (backend.screens.peekSource === "visible" ? qsTr("live screen (history available when idle)") + " · " : "")
                      + qsTr("read-only · refreshes every 2 s")
                color: theme.muted
                font.pixelSize: 11
            }
            ChoiceButton {
                text: qsTr("Close")
                hint: "Esc"
                implicitHeight: 28
                onClicked: root.close()
            }
        }
        Text {
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            visible: backend.screens.peekError !== ""
            text: qsTr("Couldn't read the terminal: %1").arg(backend.screens.peekError)
            textFormat: Text.PlainText
            color: theme.red
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        ScrollView {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 12
            clip: true
            TextArea {
                id: screen
                readOnly: true
                selectByMouse: true
                wrapMode: TextEdit.NoWrap
                textFormat: TextEdit.PlainText
                text: backend.screens.peekText !== "" ? backend.screens.peekText
                      : backend.screens.peekError === "" ? qsTr("Reading…") : ""
                color: theme.foreground
                font.family: "monospace"
                font.pixelSize: 12
                background: Rectangle { color: Qt.rgba(0, 0, 0, 0.25); radius: Math.min(4, theme.radius) }
                // Follow the end, as a terminal does, unless you scrolled up
                // or are selecting something to copy.
                property bool atEnd: true
                onTextChanged: Qt.callLater(() => {
                    const bar = scroll.ScrollBar.vertical
                    if (bar && atEnd && selectedText === "")
                        bar.position = 1 - bar.size
                })
                Connections {
                    target: scroll.ScrollBar.vertical
                    function onPositionChanged() {
                        const bar = scroll.ScrollBar.vertical
                        screen.atEnd = bar.position + bar.size >= 0.99
                    }
                }
            }
        }
    }
}
