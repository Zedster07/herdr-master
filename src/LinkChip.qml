import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// One link on a card (PROTOCOL.md 10): an icon for its kind and its label,
// the target as tooltip. Files and folders open on a click (Shift opens a
// file's folder), URLs open in the browser, commands are only copied. A
// missing path is struck through; a localhost URL has a live up/down dot.
Rectangle {
    id: chip
    required property var link
    readonly property bool missing: !link.exists
    readonly property string probeState: backend.linksRevision >= 0 && link.local ? backend.urlState(link.target) : ""

    implicitWidth: row.implicitWidth + 16
    implicitHeight: 26
    radius: Math.min(4, theme.radius)
    color: hover.hovered && !missing ? Qt.alpha(theme.accent, 0.16) : Qt.alpha(theme.foreground, 0.07)
    border.width: 1
    border.color: hover.hovered && !missing ? Qt.alpha(theme.accent, 0.6) : "transparent"
    Material.roundedScale: theme.radius

    // Only localhost URLs that are on screen get checked.
    property bool watching: false
    function syncWatch() {
        const want = link.local && chip.visible
        if (want !== watching) {
            watching = want
            backend.watchUrl(link.target, want)
        }
    }
    onVisibleChanged: syncWatch()
    Component.onCompleted: syncWatch()
    Component.onDestruction: if (watching) backend.watchUrl(link.target, false)

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 6
        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: ({file: "📄", dir: "📁", url: "🔗", command: "⌘"})[chip.link.kind] || "🔗"
            color: theme.muted
            font.pixelSize: 12
        }
        Rectangle {
            visible: chip.link.local
            anchors.verticalCenter: parent.verticalCenter
            width: 7
            height: 7
            radius: 3.5
            color: chip.probeState === "up" ? theme.green : Qt.alpha(theme.muted, 0.6)
        }
        Text {
            anchors.verticalCenter: parent.verticalCenter
            text: chip.link.label
            color: chip.missing ? theme.muted : theme.brightForeground
            font.pixelSize: 12
            font.strikeout: chip.missing
            font.family: chip.link.kind === "command" ? "monospace" : Qt.application.font.family
            elide: Text.ElideMiddle
            width: Math.min(implicitWidth, 260)
        }
        Text {
            visible: chip.missing
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("not found")
            color: theme.red
            font.pixelSize: 11
        }
    }

    HoverHandler {
        id: hover
        cursorShape: chip.missing ? Qt.ArrowCursor : Qt.PointingHandCursor
    }
    TapHandler {
        id: tap
        // The tapped eventPoint carries no modifiers; the handler's point does.
        onTapped: {
            const folder = chip.link.kind === "file" && (tap.point.modifiers & Qt.ShiftModifier) !== 0
            backend.openLink(chip.link.target, chip.link.kind, folder)
        }
    }
    ToolTip.visible: hover.hovered
    ToolTip.delay: 300
    ToolTip.text: {
        const t = chip.link.path || chip.link.target
        if (chip.missing) return qsTr("Not found: %1").arg(t)
        if (chip.link.kind === "command") return qsTr("Click to copy (never run): %1").arg(t)
        if (chip.link.kind === "file") {
            const how = backend.openerHint(t)
            return how.shift ? qsTr("%1\nClick: open with %2 · Shift-click: open with %3").arg(t, how.click, how.shift)
                             : qsTr("%1\nClick: open with %2 · Shift-click: open its folder").arg(t, how.click)
        }
        if (chip.link.local) return chip.probeState === "up" ? qsTr("%1 (answering)").arg(t)
                                                             : qsTr("%1 (not answering)").arg(t)
        return t
    }
}
