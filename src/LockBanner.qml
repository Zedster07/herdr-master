import QtQuick
import QtQuick.Layouts

// Staging locks (PROTOCOL.md 13): what's live and until when, with a
// countdown; one that has ended is greyed until it's cleared.
Rectangle {
    id: root
    readonly property var locks: backend.locks.locks
    readonly property string error: backend.locks.error
    property double now: Date.now()
    readonly property bool anyLive: locks.some(l => l.until > now)

    visible: locks.length > 0 || error !== ""
    implicitHeight: column.implicitHeight + 14
    color: anyLive ? Qt.alpha(theme.accent, 0.16) : Qt.alpha(theme.foreground, 0.05)

    Timer {
        interval: 1000
        repeat: true
        running: root.visible && root.anyLive
        triggeredOnStart: true
        onTriggered: root.now = Date.now()
    }

    function clock(ms) {
        return new Date(ms).toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
    }
    function timeLeft(ms) {
        const total = Math.max(0, Math.round((ms - now) / 1000))
        const h = Math.floor(total / 3600), m = Math.floor(total % 3600 / 60), s = total % 60
        const two = n => (n < 10 ? "0" : "") + n
        return h > 0 ? qsTr("%1:%2:%3 left").arg(h).arg(two(m)).arg(two(s)) : qsTr("%1:%2 left").arg(m).arg(two(s))
    }

    Column {
        id: column
        x: 18
        y: 7
        width: parent.width - 36
        spacing: 3
        Repeater {
            model: root.locks
            delegate: Text {
                required property var modelData
                readonly property bool ended: modelData.until <= root.now
                width: column.width
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                font.pixelSize: 13
                font.weight: ended ? Font.Normal : Font.DemiBold
                color: ended ? theme.muted : theme.brightForeground
                text: (ended ? qsTr("%1 · ended %2").arg(modelData.what).arg(root.clock(modelData.until))
                             : qsTr("%1 · until %2 · %3").arg(modelData.what).arg(root.clock(modelData.until)).arg(root.timeLeft(modelData.until)))
                      + (modelData.owner ? "  (" + modelData.owner + ")" : "")
            }
        }
        Text {
            visible: root.error !== ""
            width: column.width
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 12
            color: theme.yellow
            text: root.error
        }
    }
}
