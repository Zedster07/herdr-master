import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// This PC's share of the subscription's weekly limit (v0.20): the switch
// that puts the app's status line into Claude Code, and how the figure in
// the header is worked out.
Popup {
    id: root
    readonly property var weekly: backend.weekly
    anchors.centerIn: parent
    width: Math.min(600, win.width - 40)
    height: Math.min(implicitHeight, win.height - 40)
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: 20
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.surface
        radius: Math.min(10, theme.radius)
        border.color: Qt.alpha(theme.foreground, 0.15)
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    onOpened: {
        root.error = ""
        root.weekly.refresh()
        toggle.forceActiveFocus()
    }

    // Why the last switch didn't take ("" : it did).
    property string error: ""

    contentItem: Flickable {
        clip: true
        contentHeight: col.implicitHeight
        implicitHeight: col.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}

        ColumnLayout {
            id: col
            width: parent.width
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: qsTr("This PC's share of the weekly limit")
                    color: theme.brightForeground
                    font.pixelSize: 17
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                }
                Switch {
                    id: toggle
                    checked: root.weekly.enabled
                    Accessible.name: qsTr("Record the weekly figure from Claude Code's status line")
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Record the account's weekly figure from Claude Code's status line")
                    onToggled: {
                        root.error = root.weekly.setEnabled(checked)
                        // The backend decides: refused, the switch goes back.
                        checked = Qt.binding(() => root.weekly.enabled)
                    }
                }
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("On, this adds a status line to Claude Code (~/.claude/settings.json; a copy is kept first). "
                           + "Each time a session redraws it, the account's weekly figure is written to this app's "
                           + "state folder. Nothing leaves this PC. A status line you already have keeps showing, "
                           + "and turning this off puts the file back as it was.")
                color: theme.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Text {
                Layout.fillWidth: true
                visible: root.error !== ""
                text: root.error
                // A refusal, or a note on how it was turned off.
                color: theme.yellow
                font.pixelSize: 13
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                Accessible.role: Accessible.AlertMessage
            }
            Text {
                Layout.fillWidth: true
                text: root.weekly.label
                color: (root.weekly.state === "ready" || root.weekly.state === "provisional") ? theme.brightForeground : theme.foreground
                font.pixelSize: 15
                font.weight: Font.Medium
            }
            Text {
                Layout.fillWidth: true
                text: root.weekly.details
                color: theme.foreground
                font.pixelSize: 13
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                lineHeight: 1.15
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                ChoiceButton {
                    text: qsTr("Close")
                    implicitHeight: 30
                    onClicked: root.close()
                }
            }
        }
    }
}
