import QtQuick

// Accepts image files (or raw image data) dropped on a text input and
// attaches copies to the draft under `key`.
DropArea {
    id: area
    property string key

    onEntered: drag => drag.accept(Qt.CopyAction)
    onDropped: drop => {
        if (drop.hasUrls && drop.urls.length > 0) {
            backend.attachUrls(area.key, drop.urls)
        } else {
            const format = drop.formats.find(f => f.startsWith("image/"))
            if (format) backend.attachData(area.key, drop.getDataAsArrayBuffer(format))
        }
        drop.accept(Qt.CopyAction)
    }

    Rectangle {
        anchors.fill: parent
        visible: area.containsDrag
        radius: Math.min(6, theme.radius)
        color: Qt.alpha(theme.accent, 0.15)
        border.width: 2
        border.color: theme.accent
        Text {
            anchors.centerIn: parent
            text: qsTr("Drop to attach")
            color: theme.accent
            font.pixelSize: 13
            font.weight: Font.Medium
        }
    }
}
