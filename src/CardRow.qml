import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One row of cards (v0.5): a header with the row's name, how many cards and
// open questions it holds and a chevron, then its cards side by side in a
// row that scrolls sideways. The mouse wheel over the cards scrolls the row.
// Collapsed rows are remembered; an empty row is a one-line placeholder.
ColumnLayout {
    id: row
    property string key            // needs | running | background | idle
    property string title
    property string placeholder
    property var model
    property int sectionIndex: 0
    property color tone: theme.muted
    readonly property int cardWidth: 380
    readonly property bool empty: model.count === 0
    readonly property bool collapsed: empty || (backend.draftRevision >= 0 && backend.draft("ui#row/" + key) === "1")
    readonly property alias flick: flick

    // An agent's card in this row, or null.
    function slotOf(agent) {
        for (let i = 0; i < cards.children.length; ++i)
            if (cards.children[i].agent === agent) return cards.children[i]
        return null
    }
    // Opens the row if folded and scrolls it sideways to the agent's card.
    // Returns the card's slot (the page scroll is the caller's), or null.
    function reveal(agent) {
        const slot = slotOf(agent)
        if (!slot) return null
        if (collapsed) backend.setDraft("ui#row/" + key, "0")
        // Room on the left for the "← N" button, so it doesn't cover the card.
        flick.contentX = Math.max(0, Math.min(flick.contentWidth - flick.width, slot.x - (slot.x > 0 ? 64 : 0)))
        return slot
    }
    // Cards wholly or partly out of view on each side: said on the row's
    // edges, since a sideways row otherwise hides them without a sign.
    readonly property real room: flick.contentWidth - flick.width
    readonly property int hiddenRight: room > 1 ? Math.max(0, Math.ceil((flick.contentWidth - flick.contentX - flick.width - 1) / (cardWidth + cards.spacing))) : 0
    readonly property int hiddenLeft: room > 1 ? Math.max(0, Math.ceil((flick.contentX - 1) / (cardWidth + cards.spacing))) : 0

    function toggle() {
        if (!empty)
            backend.setDraft("ui#row/" + key, collapsed ? "0" : "1")
    }

    spacing: 8
    Material.roundedScale: theme.radius

    // Header: click (or the chevron) to collapse or expand.
    Item {
        Layout.fillWidth: true
        implicitHeight: header.implicitHeight + 6
        HoverHandler { id: headerHover; cursorShape: row.empty ? Qt.ArrowCursor : Qt.PointingHandCursor }
        TapHandler { onTapped: row.toggle() }
        RowLayout {
            id: header
            width: parent.width
            y: 3
            spacing: 8
            Text {
                visible: !row.empty
                text: "›"
                rotation: row.collapsed ? 0 : 90
                color: headerHover.hovered ? theme.accent : theme.muted
                font.pixelSize: 18
                font.weight: Font.Bold
                Layout.preferredWidth: 12
                horizontalAlignment: Text.AlignHCenter
                Behavior on rotation { NumberAnimation { duration: 100 } }
            }
            Rectangle {
                implicitWidth: 9
                implicitHeight: 9
                radius: 4.5
                color: row.empty ? Qt.alpha(row.tone, 0.4) : row.tone
            }
            Text {
                text: row.title
                color: row.empty ? theme.muted : theme.brightForeground
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }
            Text {
                visible: !row.empty
                text: row.model.count
                color: theme.muted
                font.pixelSize: 13
            }
            Rectangle {
                visible: row.model.openTotal > 0
                implicitWidth: openText.implicitWidth + 14
                implicitHeight: 20
                radius: 10
                color: Qt.alpha(theme.accent, 0.18)
                Text {
                    id: openText
                    anchors.centerIn: parent
                    text: qsTr("%n open questions", "", row.model.openTotal)
                    color: theme.accent
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
            }
            Text {
                visible: row.empty
                Layout.fillWidth: true
                text: "· " + row.placeholder
                color: theme.muted
                font.pixelSize: 12
                elide: Text.ElideRight
            }
            Item { Layout.fillWidth: true; visible: !row.empty }
        }
    }

    // The cards. Vertical wheel turns into sideways scrolling here, unless
    // the row has nothing to scroll (then the page scrolls).
    MouseArea {
        Layout.fillWidth: true
        visible: !row.collapsed
        implicitHeight: flick.height
        acceptedButtons: Qt.NoButton
        onWheel: wheel => {
            const room = flick.contentWidth - flick.width
            if (room <= 0) {
                wheel.accepted = false
                return
            }
            const delta = wheel.pixelDelta.y !== 0 || wheel.pixelDelta.x !== 0
                        ? (wheel.pixelDelta.x !== 0 ? wheel.pixelDelta.x : wheel.pixelDelta.y)
                        : (wheel.angleDelta.x !== 0 ? wheel.angleDelta.x : wheel.angleDelta.y)
            flick.contentX = Math.max(0, Math.min(room, flick.contentX - delta))
            wheel.accepted = true
        }

        Flickable {
            id: flick
            width: parent.width
            height: cards.height + (hbar.visible ? hbar.height + 4 : 0)
            contentWidth: cards.width
            contentHeight: cards.height
            flickableDirection: Flickable.HorizontalFlick
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            // Always shown when the row is wider than the window, so it's
            // clear there's more to the side.
            ScrollBar.horizontal: ScrollBar { id: hbar; policy: row.room > 1 ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded }
            Behavior on contentX {
                id: xBehavior
                enabled: !flick.moving
                NumberAnimation { id: xAnim; duration: 120; easing.type: Easing.OutCubic }
            }
            // Where the row is going: a second click during the slide pages
            // on from there, not from wherever the slide has got to.
            function aim() { return xAnim.running ? xBehavior.targetValue : contentX }

            Row {
                id: cards
                spacing: 14
                Repeater {
                    model: row.model
                    delegate: Item {
                        id: slot
                        required property int index
                        required property string agent
                        required property string label
                        required property var topic
                        required property var headline
                        required property var briefing
                        required property var cardState
                        required property var updatedAt
                        required property var questions
                        required property var actions
                        required property var history
                        required property string liveStatus
                        required property bool gone
                        required property int openCount
                        required property bool provisional
                        required property int background
                        required property string headlineRich
                        required property var links
                        required property string defaultLabel
                        required property var teamRole
                        // Tab order: rows top to bottom, then left to right.
                        readonly property int orderIndex: row.sectionIndex * 1000 + index
                        width: row.cardWidth
                        height: card.implicitHeight
                        // A ring that fades, to show which card was asked for
                        // (Team view: the agent's name).
                        function flash() { flashAnim.restart() }
                        AgentCard {
                            id: card
                            width: row.cardWidth
                            card: slot
                            rowFlick: flick
                        }
                        Rectangle {
                            id: flashRing
                            anchors.fill: parent
                            color: "transparent"
                            border.color: theme.accent
                            border.width: 3
                            radius: Math.min(10, theme.radius)
                            opacity: 0
                            NumberAnimation { id: flashAnim; target: flashRing; property: "opacity"; from: 1; to: 0; duration: 1800; easing.type: Easing.InQuad }
                        }
                    }
                }
            }
        }

        // "3 more →" / "← 2": cards out of view; a click scrolls a page.
        ChoiceButton {
            visible: row.hiddenRight > 0
            z: 2
            anchors { right: parent.right; rightMargin: 8; top: parent.top; topMargin: 8 }
            primary: true
            text: qsTr("%n more →", "", row.hiddenRight)
            Accessible.name: qsTr("%n more cards to the right", "", row.hiddenRight)
            onClicked: flick.contentX = Math.min(row.room, flick.aim() + flick.width - 60)
        }
        ChoiceButton {
            visible: row.hiddenLeft > 0
            z: 2
            anchors { left: parent.left; leftMargin: 8; top: parent.top; topMargin: 8 }
            primary: true
            text: qsTr("← %n", "", row.hiddenLeft)
            Accessible.name: qsTr("%n more cards to the left", "", row.hiddenLeft)
            onClicked: flick.contentX = Math.max(0, flick.aim() - flick.width + 60)
        }
    }
}
