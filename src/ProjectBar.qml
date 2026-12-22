import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The projects (PROTOCOL.md 30), under the header: all of them, or one board.
Rectangle {
    id: bar
    implicitHeight: 40
    color: theme.surfaceDark

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 18
        anchors.rightMargin: 14
        spacing: 8

        ChoiceButton {
            text: qsTr("All projects")
            implicitHeight: 28
            primary: win.project === "all"
            ToolTip.visible: hovered
            ToolTip.text: "Ctrl+0"
            onClicked: win.showProject("all")
        }
        Repeater {
            model: backend.projects.list
            delegate: ChoiceButton {
                required property var modelData
                required property int index
                // Re-read when a card changes.
                readonly property int waiting: backend.cards.openTotal >= 0 ? backend.projectOpen(modelData.id) : 0
                text: (modelData.emoji ? modelData.emoji + " " : "") + modelData.name
                      + (waiting > 0 ? "  · " + waiting : "")
                implicitHeight: 28
                primary: win.onBoard && win.shownProject === modelData.id
                ToolTip.visible: hovered
                ToolTip.text: (waiting > 0 ? qsTr("%n open questions", "", waiting) + " · " : "")
                              + (index < 9 ? "Ctrl+" + (index + 1) : "")
                onClicked: win.showProject(modelData.id)
            }
        }
        Item { Layout.fillWidth: true }
    }
}
