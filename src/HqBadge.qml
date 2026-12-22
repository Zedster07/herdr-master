import QtQuick
import QtQuick.Controls

// The HQ badge, next to master's status in the header.
// Hidden while the plugin is off. It only shows; clicking opens nothing yet
//.
Item {
    id: root
    readonly property var hq: backend.hq
    readonly property string state: hq.state
    readonly property var info: hq.badge
    readonly property var failing: info.feeds_failing || []
    readonly property var warnings: info.feeds_warnings || []
    readonly property bool amber: state === "online" && failing.length > 0
    readonly property color dotColor: state === "refused" ? theme.red
                                      : state === "offline" ? theme.muted
                                      : amber ? theme.yellow : theme.green
    visible: state !== "off"
    implicitWidth: row.implicitWidth
    implicitHeight: row.implicitHeight

    function summary() {
        if (state === "refused") return qsTr("HQ ✕ token refused")
        if (state === "offline") return qsTr("HQ ○ offline")
        let text = qsTr("HQ ● online")
        if ((info.review_waiting || 0) > 0) text += " · " + qsTr("%1 to review").arg(info.review_waiting)
        if ((info.answers_waiting || 0) > 0) text += " · " + qsTr("%1 from your answers").arg(info.answers_waiting)
        return text
    }
    function details() {
        const lines = []
        if (hq.lastError !== "") lines.push(hq.lastError)
        for (const f of failing) lines.push(qsTr("failing: %1").arg(f))
        for (const w of warnings) lines.push(w)
        return lines.join("\n")
    }

    Row {
        id: row
        spacing: 6
        Rectangle {
            width: 8; height: 8; radius: 4
            anchors.verticalCenter: parent.verticalCenter
            color: root.dotColor
        }
        Text {
            text: root.summary()
            color: root.state === "refused" ? theme.red : theme.foreground
            font.pixelSize: 13
            textFormat: Text.PlainText
        }
    }
    HoverHandler { id: hover }
    ToolTip.visible: hover.hovered && root.details() !== ""
    ToolTip.text: root.details()
    Accessible.role: Accessible.StaticText
    Accessible.name: root.summary() + (root.details() !== "" ? ", " + root.details() : "")
}
