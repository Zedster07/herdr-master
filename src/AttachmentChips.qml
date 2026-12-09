import QtQuick
import QtQuick.Controls

// Thumbnails of the images drafted under `key`, each with a ✕ to remove it.
Flow {
    id: chips
    property string key
    readonly property var paths: backend.draftRevision >= 0 ? backend.images(key) : []
    visible: paths.length > 0
    spacing: 6

    Repeater {
        model: chips.paths
        delegate: Rectangle {
            id: chip
            required property string modelData
            width: 64
            height: 64
            radius: Math.min(5, theme.radius)
            color: Qt.alpha(theme.foreground, 0.05)
            border.color: Qt.alpha(theme.foreground, 0.14)
            clip: true

            Image {
                anchors.fill: parent
                anchors.margins: 1
                source: "file://" + chip.modelData
                sourceSize.width: 128
                sourceSize.height: 128
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
            }
            HoverHandler { id: chipHover }
            ToolTip.visible: chipHover.hovered
            ToolTip.text: chip.modelData

            Rectangle {
                anchors.top: parent.top
                anchors.right: parent.right
                anchors.margins: 3
                width: 20
                height: 20
                radius: 10
                color: removeTap.pressed ? theme.red : Qt.rgba(0, 0, 0, 0.7)
                Text {
                    anchors.centerIn: parent
                    text: "✕"
                    color: "white"
                    font.pixelSize: 11
                }
                TapHandler {
                    id: removeTap
                    onTapped: backend.removeImage(chips.key, chip.modelData)
                }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
            }
        }
    }
}
