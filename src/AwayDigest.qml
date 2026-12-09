import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// "While you were away" (v0.9): one card on the first input after the user
// was idle or the machine slept: what finished, what's waiting, what failed.
Rectangle {
    id: root
    readonly property var d: backend.away.digest
    readonly property var finished: d.finished || []
    readonly property var waiting: d.waiting || []
    readonly property var failed: d.failed || []
    visible: d.until !== undefined
    implicitHeight: visible ? col.implicitHeight + 24 : 0
    color: Qt.alpha(theme.accent, 0.08)
    border.width: 1
    border.color: Qt.alpha(theme.accent, 0.5)
    radius: Math.min(8, theme.radius)

    function clock(ms) { return Qt.formatTime(new Date(ms), Qt.locale().timeFormat(Locale.ShortFormat)) }

    ColumnLayout {
        id: col
        anchors.fill: parent
        anchors.margins: 12
        spacing: 6
        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: root.visible ? qsTr("While you were away (since %1, %n min)", "", root.d.minutes).arg(root.clock(root.d.since)) : ""
                color: theme.brightForeground
                font.pixelSize: 15
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            ChoiceButton {
                text: qsTr("Dismiss")
                implicitHeight: 28
                onClicked: backend.away.dismiss(root.d.until)
            }
        }
        Text {
            Layout.fillWidth: true
            visible: root.finished.length > 0
            text: qsTr("Finished: %1").arg(root.finished.join(", "))
            color: theme.green
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Repeater {
            model: root.waiting
            delegate: Text {
                required property var modelData
                Layout.fillWidth: true
                text: qsTr("Was waiting for you at %1: %2 · %3").arg(root.clock(root.d.until)).arg(modelData.agent).arg(modelData.what)
                color: theme.accent
                font.pixelSize: 13
                wrapMode: Text.Wrap
                HoverHandler { cursorShape: Qt.PointingHandCursor }
                TapHandler { onTapped: backend.showWindow(modelData.agent) }
            }
        }
        Repeater {
            model: root.failed
            delegate: Text {
                required property var modelData
                Layout.fillWidth: true
                text: qsTr("Failed: %1 · %2").arg(modelData.agent).arg(modelData.what)
                color: theme.red
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
        }
    }
}
