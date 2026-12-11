import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// New agent (v0.9): a job and a folder, sent to master as
// "[dashboard] general: new agent: <job> in <folder>". Master names it and
// starts it; the app starts nothing itself.
Popup {
    id: root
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
    onOpened: job.forceActiveFocus()
    // A model picked and then cancelled isn't carried to the next agent.
    onClosed: picker.reset()

    readonly property string folderText: folder.text.trim()
    readonly property bool folderOk: folderText === "" || backend.folderExists(folderText)
    readonly property bool ready: job.text.trim() !== "" && folderOk

    function send() {
        if (!ready)
            return
        if (backend.requestNewAgent(job.text, folder.text, picker.model_)) {
            job.text = ""
            folder.text = ""
            picker.reset()
            close()
        }
    }

    contentItem: ColumnLayout {
        spacing: 12
        Text {
            Layout.fillWidth: true
            text: qsTr("New agent")
            color: theme.brightForeground
            font.pixelSize: 17
            font.weight: Font.DemiBold
        }
        TextField {
            id: job
            Layout.fillWidth: true
            placeholderText: qsTr("What should it do?")
            Keys.onReturnPressed: root.send()
            Keys.onEnterPressed: root.send()
        }
        TextField {
            id: folder
            Layout.fillWidth: true
            placeholderText: qsTr("In which folder? (empty: your home)")
            Keys.onReturnPressed: root.send()
            Keys.onEnterPressed: root.send()
        }
        Text {
            Layout.fillWidth: true
            visible: !root.folderOk
            text: qsTr("There's no folder %1 (give a full path, or start with ~/)").arg(root.folderText)
            color: theme.red
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        ModelPicker {
            id: picker
            Layout.fillWidth: true
        }
        Text {
            Layout.fillWidth: true
            text: qsTr("Sent to %1, which names and starts it.").arg(backend.target)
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
                text: qsTr("Ask master")
                hint: "↵"
                primary: true
                enabled: root.ready
                onClicked: root.send()
            }
        }
    }
}
