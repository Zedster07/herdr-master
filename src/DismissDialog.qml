import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Asks before putting away the card of an agent that isn't running
// (PROTOCOL.md 29). Nothing is stopped and the card file stays.
Popup {
    id: dialog
    property string agent
    property string label
    property int questions: 0
    function ask(agent, label) {
        dialog.agent = agent
        dialog.label = label
        dialog.questions = backend.openQuestions(agent)
        dialog.open()
    }
    anchors.centerIn: parent
    width: Math.min(460, parent ? parent.width - 40 : 460)
    modal: true
    focus: true
    padding: 20
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.surface
        radius: Math.min(10, theme.radius)
        border.color: Qt.alpha(theme.foreground, 0.15)
    }
    onOpened: confirm.forceActiveFocus()
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    contentItem: ColumnLayout {
        spacing: 12
        Text {
            Layout.fillWidth: true
            text: qsTr("Dismiss %1?").arg(dialog.label)
            color: theme.brightForeground
            font.pixelSize: 17
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: dialog.questions > 0
            text: qsTr("%n questions on it stay unanswered; %1 is told.", "", dialog.questions).arg(backend.targetFor(dialog.agent))
            color: theme.yellow
            font.pixelSize: 14
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            text: qsTr("It isn't running, so there's nothing to stop. The card is kept: show it again from the side panel. It also comes back if the agent starts again.")
            color: theme.foreground
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            spacing: 8
            ChoiceButton {
                text: qsTr("Cancel")
                focusPolicy: Qt.StrongFocus
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
                onClicked: dialog.close()
            }
            ChoiceButton {
                id: confirm
                text: qsTr("Dismiss card")
                hint: "↵"
                primary: true
                focusPolicy: Qt.StrongFocus
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
                onClicked: {
                    dialog.close()
                    backend.dismissCard(dialog.agent)
                }
            }
        }
    }
}
