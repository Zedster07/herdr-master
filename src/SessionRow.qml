import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A clickable session in an idle workspace's list.
Rectangle {
    id: row
    property string title
    property string detail
    property string error
    property string tip
    property bool busy: false
    property bool strong: false
    signal activated()

    implicitHeight: content.implicitHeight + 10
    radius: Math.min(4, theme.radius)
    color: hover.hovered && enabled ? Qt.alpha(theme.foreground, 0.10) : "transparent"
    opacity: enabled || busy ? 1 : 0.55

    HoverHandler { id: hover; cursorShape: row.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor }
    TapHandler { enabled: row.enabled; onTapped: row.activated() }
    ToolTip.visible: hover.hovered && row.tip !== "" && row.enabled
    ToolTip.delay: 600
    ToolTip.text: row.tip

    ColumnLayout {
        id: content
        x: 6
        y: 5
        width: parent.width - 12
        spacing: 1
        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: row.title
                color: row.strong ? theme.accent : theme.foreground
                font.pixelSize: 13
                font.weight: row.strong ? Font.DemiBold : Font.Normal
                elide: Text.ElideRight
            }
            Text {
                visible: row.busy
                text: qsTr("Starting…")
                color: theme.accent
                font.pixelSize: 11
            }
        }
        Text {
            Layout.fillWidth: true
            visible: text !== ""
            text: row.detail
            color: theme.muted
            font.pixelSize: 11
            elide: Text.ElideMiddle
        }
        Text {
            Layout.fillWidth: true
            visible: text !== ""
            text: row.error
            color: theme.red
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }
    }
}
