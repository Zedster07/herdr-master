import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Which model an agent starts with (v0.22, PROTOCOL.md section 28). The
// first choice is the role's own; Fable is only ever used when picked here.
ColumnLayout {
    id: root
    // The role's model when the agent is known, else "".
    property string roleModel: ""
    // "" for the role's model.
    readonly property string model_: values[box.currentIndex] || ""
    readonly property var values: ["", "opus", "sonnet", "haiku", "fable"]
    function reset() { box.currentIndex = 0 }
    spacing: 4

    RowLayout {
        Layout.fillWidth: true
        spacing: 10
        Text {
            text: qsTr("Model")
            color: theme.foreground
            font.pixelSize: 13
        }
        ComboBox {
            id: box
            Layout.fillWidth: true
            model: [root.roleModel !== "" ? qsTr("The role's model (%1)").arg(root.roleModel) : qsTr("The role's model (automatic)"),
                    "Opus", "Sonnet", "Haiku", qsTr("Fable (only if you pick it)")]
        }
    }
    Text {
        Layout.fillWidth: true
        text: root.model_ === "fable" ? qsTr("Fable is never chosen automatically. It will be used because you picked it here.")
                                      : qsTr("Risky work (payments, sign-in, security, data loss, production) goes to Opus.")
        color: root.model_ === "fable" ? theme.yellow : theme.muted
        font.pixelSize: 12
        wrapMode: Text.Wrap
    }
}
