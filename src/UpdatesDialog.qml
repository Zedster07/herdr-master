import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Updates (v0.21): what GitHub's latest release is, its notes, and Update,
// which runs the release's own installer in a terminal window.
Popup {
    id: root
    readonly property var releases: backend.releases
    anchors.centerIn: parent
    width: Math.min(620, win.width - 40)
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
    onOpened: closeButton.forceActiveFocus()
    onClosed: root.error = ""

    // Why Update didn't start ("" : it did).
    property string error: ""

    contentItem: ColumnLayout {
        spacing: 10

        Text {
            Layout.fillWidth: true
            text: qsTr("Updates")
            color: theme.brightForeground
            font.pixelSize: 17
            font.weight: Font.DemiBold
        }
        Text {
            Layout.fillWidth: true
            text: qsTr("This is Herdr Master %1. Updates come from the releases of github.com/Zedster07/herdr-master; looking for them sends GitHub nothing about you.")
                  .arg(root.releases.current)
            color: theme.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            text: root.releases.message !== "" ? root.releases.message : qsTr("Not checked yet.")
            color: root.releases.state === "error" ? theme.yellow
                   : root.releases.available ? theme.accent : theme.foreground
            font.pixelSize: 15
            font.weight: Font.Medium
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
        // The release's notes, as GitHub has them (plain text: nothing in
        // them is loaded or run).
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(notesText.implicitHeight + 16, 220)
            visible: root.releases.available && root.releases.notes !== ""
            clip: true
            background: Rectangle { color: Qt.alpha(theme.foreground, 0.05); radius: Math.min(6, theme.radius) }
            TextArea {
                id: notesText
                readOnly: true
                text: root.releases.notes
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                color: theme.foreground
                font.pixelSize: 12
                background: null
            }
        }
        Text {
            Layout.fillWidth: true
            visible: root.releases.available && root.releases.updateState === ""
            text: qsTr("Update downloads release %1 from GitHub over HTTPS, checks the package against its checksum (that catches a damaged download) and opens a terminal window running the release's installer, which asks for your password itself. Nothing is installed without it.")
                  .arg(root.releases.latest)
            color: theme.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: root.releases.elsewhere !== "" && (root.releases.available || root.releases.updateState !== "")
            text: root.releases.elsewhere
            color: theme.yellow
            font.pixelSize: 12
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }
        Text {
            Layout.fillWidth: true
            visible: text !== ""
            text: root.error !== "" ? root.error : root.releases.updateMessage
            color: root.error !== "" || root.releases.updateState === "failed" ? theme.yellow
                   : root.releases.updateState === "installed" ? theme.green : theme.foreground
            font.pixelSize: 13
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            Accessible.role: Accessible.AlertMessage
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            ChoiceButton {
                text: root.releases.state === "checking" ? qsTr("Looking…") : qsTr("Look again")
                enabled: root.releases.state !== "checking"
                implicitHeight: 30
                onClicked: root.releases.check()
            }
            Item { Layout.fillWidth: true }
            ChoiceButton {
                visible: root.releases.available && (root.releases.updateState === "" || root.releases.updateState === "failed")
                primary: true
                text: qsTr("Update to %1").arg(root.releases.latest)
                implicitHeight: 30
                onClicked: root.error = root.releases.update()
            }
            ChoiceButton {
                visible: root.releases.updateState === "installed"
                enabled: !root.releases.restarting
                text: root.releases.restarting ? qsTr("Restarting…") : qsTr("Restart now")
                implicitHeight: 30
                onClicked: root.releases.restart()
            }
            ChoiceButton {
                visible: root.releases.updateState === "installing"
                text: qsTr("Stop waiting")
                implicitHeight: 30
                onClicked: root.releases.cancelUpdate()
            }
            ChoiceButton {
                id: closeButton
                text: qsTr("Close")
                implicitHeight: 30
                onClicked: root.close()
            }
        }
    }
}
