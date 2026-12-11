import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// New task (fresh session), v0.22: refused while the agent works, waits at a
// prompt, holds a lock or runs background tasks; else master is asked to hand
// off, exit and start it anew (PROTOCOL.md section 28).
Popup {
    id: root
    property string agent: ""
    property string label: ""
    property string blocker: ""
    anchors.centerIn: parent
    width: Math.min(520, win.width - 40)
    modal: true
    focus: true
    padding: 20
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.surface
        radius: Math.min(10, theme.radius)
        border.color: Qt.alpha(theme.foreground, 0.15)
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    onClosed: picker.reset()

    function ask(name, title) {
        // What was typed for another agent doesn't go to this one.
        if (name !== agent) {
            task.text = ""
            picker.reset()
        }
        agent = name
        label = title
        blocker = backend.freshSessionBlocker(name)
        picker.roleModel = backend.roleModel(name)
        open()
        task.forceActiveFocus()
    }
    function send() {
        if (task.text.trim() === "" || blocker !== "")
            return
        if (backend.requestFreshSession(agent, task.text, picker.model_)) {
            task.text = ""
            picker.reset()
            close()
        } else {
            blocker = backend.freshSessionBlocker(agent)
        }
    }
    // The reason goes away (or appears) while the dialog is open.
    Timer {
        interval: 1000
        repeat: true
        running: root.opened
        onTriggered: root.blocker = backend.freshSessionBlocker(root.agent)
    }

    contentItem: ColumnLayout {
        spacing: 12
        Text {
            Layout.fillWidth: true
            text: qsTr("New task for %1 (fresh session)").arg(root.label)
            color: theme.brightForeground
            font.pixelSize: 17
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: root.blocker !== ""
            text: qsTr("Not now: %1").arg(root.blocker)
            color: theme.red
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        TextField {
            id: task
            Layout.fillWidth: true
            placeholderText: qsTr("What is the new task?")
            Keys.onReturnPressed: root.send()
            Keys.onEnterPressed: root.send()
        }
        ModelPicker {
            id: picker
            Layout.fillWidth: true
        }
        Text {
            Layout.fillWidth: true
            text: qsTr("%1 has it write down where it stands, checks nothing is left unrecorded, exits it and starts it again with only this task. For a follow-up to its current work, send it as an ordinary task instead.").arg(backend.target)
            color: theme.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            spacing: 8
            ChoiceButton {
                text: qsTr("Cancel")
                onClicked: root.close()
            }
            ChoiceButton {
                text: qsTr("Start fresh")
                hint: "↵"
                primary: true
                enabled: root.blocker === "" && task.text.trim() !== ""
                onClicked: root.send()
            }
        }
    }
}
