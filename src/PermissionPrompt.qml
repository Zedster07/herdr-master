import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// A blocked agent's permission prompt (v0.9), read from its screen. Approve
// presses "1" (the dialog's first option, a plain "Yes") and Deny presses
// Esc, each only after the screen is read again and still shows this very
// prompt. Nothing here is ever pressed on its own.
Rectangle {
    id: root
    property string agent
    property bool active: true
    readonly property var p: backend.screens.revision >= 0 ? backend.screens.prompt(agent) : ({})
    readonly property bool known: p.found === true
    readonly property bool busy: p.busy === true

    visible: active && (p.found !== undefined || (p.error || "") !== "")
    implicitHeight: col.implicitHeight + 20
    radius: Math.min(6, theme.radius)
    color: Qt.alpha(theme.red, 0.08)
    border.width: 1
    border.color: Qt.alpha(theme.red, 0.45)

    ColumnLayout {
        id: col
        anchors.fill: parent
        anchors.margins: 10
        spacing: 6

        Text {
            Layout.fillWidth: true
            text: root.known ? (root.p.title || qsTr("Permission prompt")) : qsTr("Waiting at a prompt the app can't answer")
            color: theme.brightForeground
            font.pixelSize: 13
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: (root.p.error || "") !== ""
            text: root.p.error || ""
            color: theme.red
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        // What it wants to do, as Claude shows it.
        Rectangle {
            Layout.fillWidth: true
            visible: bodyText.text !== ""
            implicitHeight: Math.min(bodyText.implicitHeight, 180) + 12
            radius: Math.min(4, theme.radius)
            color: Qt.alpha(theme.foreground, 0.06)
            clip: true
            Flickable {
                anchors.fill: parent
                anchors.margins: 6
                contentHeight: bodyText.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: bodyText.implicitHeight > 180 ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded }
                Text {
                    id: bodyText
                    width: parent.width
                    text: root.known ? (root.p.body || "") : (root.p.excerpt || "")
                    color: theme.foreground
                    font.family: "monospace"
                    font.pixelSize: 12
                    wrapMode: Text.WrapAnywhere
                    textFormat: Text.PlainText
                }
            }
        }
        Text {
            Layout.fillWidth: true
            visible: root.known
            text: root.p.question || ""
            color: theme.foreground
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Repeater {
            model: root.known ? root.p.options : []
            delegate: Text {
                required property string modelData
                required property int index
                Layout.fillWidth: true
                text: modelData
                color: index === 0 ? theme.green : theme.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: root.known
            spacing: 8
            ChoiceButton {
                text: qsTr("Approve")
                primary: true
                enabled: !root.busy
                implicitHeight: 30
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Presses 1 in %1's terminal: \"%2\", for exactly what's shown above. It's checked again first.")
                              .arg(root.agent).arg(root.p.approveLabel || "")
                onClicked: backend.screens.approve(root.agent, root.p.fingerprint)
            }
            ChoiceButton {
                text: qsTr("Deny")
                enabled: !root.busy
                implicitHeight: 30
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Presses Esc in %1's terminal: cancels, and Claude asks what to do instead.").arg(root.agent)
                onClicked: backend.screens.deny(root.agent, root.p.fingerprint)
            }
            Text {
                Layout.fillWidth: true
                text: root.busy ? qsTr("Checking the prompt…") : qsTr("Approve answers \"%1\" to this prompt only").arg(root.p.approveLabel || "")
                color: theme.muted
                font.pixelSize: 11
                elide: Text.ElideRight
            }
        }
        Text {
            Layout.fillWidth: true
            visible: !root.known && (root.p.error || "") === ""
            text: qsTr("Answer it in herdr, or Peek to see more.")
            color: theme.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
    }
}
