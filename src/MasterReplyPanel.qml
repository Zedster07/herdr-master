import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Master's last reply to the user (v0.6.6), under the message box: read
// from master's Claude transcript, rendered as Markdown with its paths and
// URLs as links. Collapsible and resizable; both are remembered.
Rectangle {
    id: panel
    readonly property var reply: backend.reply
    readonly property bool open: !(backend.draftRevision >= 0 && backend.draft("ui#reply/closed") === "1")
    // The body's height: what the user dragged it to, else 30% of the window.
    // While dragging, the dragged height; the binding stays intact so a
    // smaller window still clamps it afterwards.
    property real dragHeight: -1
    readonly property real bodyHeight: {
        if (dragHeight >= 0) return clampHeight(dragHeight)
        const saved = backend.draftRevision >= 0 ? parseInt(backend.draft("ui#reply/height")) : NaN
        return clampHeight(isNaN(saved) ? win.height * 0.3 : saved)
    }
    property real inputHeight: 0
    // At most 70% of the window, and always leaving the cards 160 px
    // (below the 54 px header and the message box).
    function clampHeight(h) {
        return Math.max(80, Math.min(h, win.height * 0.7, win.height - 54 - inputHeight - header.height - 160))
    }
    readonly property bool working: panel.reply.status === "working"

    Layout.fillWidth: true
    implicitHeight: header.height + (open ? bodyHeight : 0)
    color: theme.surfaceDark

    // Drag the top edge to resize (only when open).
    Rectangle {
        id: handle
        visible: panel.open
        anchors.top: parent.top
        width: parent.width
        height: 6
        z: 2
        color: dragArea.containsMouse || dragArea.pressed ? Qt.alpha(theme.accent, 0.5) : Qt.alpha(theme.foreground, 0.06)
        MouseArea {
            id: dragArea
            anchors.fill: parent
            anchors.topMargin: -3
            hoverEnabled: true
            preventStealing: true
            cursorShape: Qt.SizeVerCursor
            property real startY
            property real startHeight
            property bool moved: false
            onPressed: mouse => {
                startY = mapToItem(null, 0, mouse.y).y
                startHeight = panel.bodyHeight
                moved = false
            }
            onPositionChanged: mouse => {
                if (pressed && Math.abs(mapToItem(null, 0, mouse.y).y - startY) >= 2)
                    moved = true
                if (pressed && moved)
                    panel.dragHeight = panel.clampHeight(startHeight + startY - mapToItem(null, 0, mouse.y).y)
            }
            onReleased: {
                // A click without a drag keeps the height as it was.
                if (moved && panel.dragHeight >= 0)
                    backend.setDraft("ui#reply/height", String(Math.round(panel.dragHeight)))
                panel.dragHeight = -1
            }
            onCanceled: panel.dragHeight = -1
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 18
        anchors.rightMargin: 14
        spacing: 0

        RowLayout {
            id: header
            Layout.fillWidth: true
            Layout.preferredHeight: 36
            spacing: 8
            Text {
                text: panel.open ? "⌄" : "›"
                color: theme.muted
                font.pixelSize: 15
            }
            Text {
                text: panel.reply.time !== "" ? qsTr("%1 · %2").arg(backend.shownTarget).arg(panel.reply.time) : qsTr("%1's last reply").arg(backend.shownTarget)
                color: theme.brightForeground
                font.pixelSize: 13
                font.weight: Font.Medium
            }
            Text {
                visible: panel.working
                text: qsTr("%1 is working…").arg(backend.shownTarget)
                color: theme.accent
                font.pixelSize: 12
                SequentialAnimation on opacity {
                    running: panel.working
                    loops: Animation.Infinite
                    NumberAnimation { to: 0.4; duration: 700 }
                    NumberAnimation { to: 1; duration: 700 }
                }
            }
            Text {
                Layout.fillWidth: true
                visible: !panel.open && panel.reply.text !== ""
                text: panel.reply.preview
                color: theme.muted
                font.pixelSize: 12
                elide: Text.ElideRight
            }
            Item { Layout.fillWidth: true; visible: panel.open || panel.reply.text === "" }
            ChoiceButton {
                visible: panel.reply.text !== ""
                text: copied.running ? qsTr("Copied") : qsTr("Copy")
                implicitHeight: 26
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Copy %1's reply (Markdown)").arg(backend.shownTarget)
                onClicked: {
                    backend.copyText(panel.reply.text)
                    copied.restart()
                }
                Timer { id: copied; interval: 1500 }
            }
            // The header (outside the button) opens and closes the panel.
            TapHandler {
                onTapped: backend.setDraft("ui#reply/closed", panel.open ? "1" : "0")
            }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
        }

        Flickable {
            id: flick
            visible: panel.open
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.bottomMargin: 8
            clip: true
            contentWidth: width
            contentHeight: body.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            // A new reply starts at its top.
            Connections {
                target: panel.reply
                property string shown: panel.reply.text
                function onChanged() {
                    if (panel.reply.text !== shown) {
                        shown = panel.reply.text
                        flick.contentY = 0
                    }
                }
            }
            ScrollBar.vertical: ScrollBar { policy: flick.contentHeight > flick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded }

            ColumnLayout {
                id: body
                width: flick.width - 14
                spacing: 8
                Text {
                    Layout.fillWidth: true
                    visible: panel.reply.problem !== ""
                    // Above an older reply it says why it may be out of date.
                    text: panel.reply.text !== "" ? qsTr("Showing the last reply found. %1").arg(panel.reply.problem) : panel.reply.problem
                    color: theme.muted
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
                Text {
                    Layout.fillWidth: true
                    visible: panel.reply.text !== ""
                    text: panel.reply.linked !== "" ? backend.briefingHtml(panel.reply.linked, theme.accent) : ""
                    textFormat: Text.RichText
                    color: theme.foreground
                    font.pixelSize: 13
                    lineHeight: 1.15
                    wrapMode: Text.Wrap
                    onLinkActivated: link => backend.openHref(link)
                    HoverHandler { cursorShape: parent.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor }
                }
                Flow {
                    Layout.fillWidth: true
                    visible: panel.reply.links.length > 0
                    spacing: 6
                    Repeater {
                        model: panel.reply.links
                        delegate: LinkChip {
                            required property var modelData
                            link: modelData
                        }
                    }
                }
            }
        }
    }
}
