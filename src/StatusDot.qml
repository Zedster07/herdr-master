import QtQuick

// Live agent status from herdr: working pulses green, blocked is red, done is
// a steady green, idle is a quiet dot, gone/offline is an empty ring.
Item {
    id: dot
    property string status: "unknown"
    property int size: 10
    implicitWidth: size
    implicitHeight: size

    readonly property color fill: {
        switch (status) {
        case "working": return theme.green
        case "blocked": return theme.red
        case "done": return theme.green
        case "idle": return theme.muted
        default: return "transparent"
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: dot.fill
        border.width: dot.fill === "transparent" || dot.status === "idle" ? 1 : 0
        border.color: theme.muted
    }

    // A ring that keeps expanding while the agent works.
    Rectangle {
        id: ring
        anchors.centerIn: parent
        width: dot.size
        height: width
        radius: width / 2
        color: "transparent"
        border.width: 2
        border.color: theme.green
        visible: dot.status === "working"
        opacity: 0
        SequentialAnimation on width {
            running: ring.visible
            loops: Animation.Infinite
            NumberAnimation { from: dot.size; to: dot.size * 2.4; duration: 1100; easing.type: Easing.OutCubic }
        }
        SequentialAnimation on opacity {
            running: ring.visible
            loops: Animation.Infinite
            NumberAnimation { from: 0.8; to: 0; duration: 1100; easing.type: Easing.OutCubic }
        }
    }
}
