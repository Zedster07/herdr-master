import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1280
    height: 860
    minimumWidth: 560
    minimumHeight: 460
    visible: true
    // The open decisions (v0.18) in the title too: seen from the task bar.
    title: backend.decisions.count > 0 ? "Herdr Master (" + backend.decisions.count + ")" : "Herdr Master"
    color: theme.background

    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground
    Material.roundedScale: theme.radius

    property bool helpVisible: false

    function typing() {
        const item = win.activeFocusItem
        return item && (item instanceof TextInput || item instanceof TextEdit)
    }

    function masterText(status) {
        switch (status) {
        case "working": return qsTr("working")
        case "blocked": return qsTr("blocked")
        case "done": return qsTr("done")
        case "idle": return qsTr("idle")
        case "offline": return qsTr("herdr offline")
        case "gone": return qsTr("not running")
        default: return qsTr("status unknown")
        }
    }

    // Not behind Peek, New agent or a dialog (help itself is fine).
    Shortcut { sequence: "?"; context: Qt.ApplicationShortcut; enabled: !win.typing() && (!win.overlayOpen || win.helpVisible); onActivated: win.helpVisible = !win.helpVisible }
    Shortcut { sequence: "Q"; context: Qt.ApplicationShortcut; enabled: !win.typing() && (!win.overlayOpen || win.helpVisible); onActivated: Qt.quit() }
    Shortcut { sequence: "Ctrl+Q"; context: Qt.ApplicationShortcut; onActivated: Qt.quit() }
    Shortcut { sequence: "/"; context: Qt.ApplicationShortcut; enabled: !win.typing() && !win.overlayOpen; onActivated: input.forceActiveFocus() }
    // Triage (v0.8): J/K walk the open questions of every card.
    function currentBlock() {
        let item = win.activeFocusItem
        while (item && item.moveOpenTarget === undefined) item = item.parent
        return item
    }
    readonly property bool overlayOpen: win.helpVisible || pendingPopup.opened || closeDialog.opened
                                        || peekDrawer.opened || newAgentDialog.opened || phoneDialog.opened
                                        || storiesDialog.opened || teamDialog.opened || techDialog.opened || scoutDialog.opened
                                        || decisionsDialog.opened || linksDialog.opened
    function openPeek(agent, label) { peekDrawer.show(agent, label) }
    // Shows an agent's card on the board (Team view): opens its row, scrolls
    // to it and rings it. False when the board has no card for the agent.
    function hasCard(agent) {
        return [needsRow, runningRow, backgroundRow, idleRow].some(r => r.slotOf(agent) !== null)
    }
    function revealCard(agent) {
        for (const r of [needsRow, runningRow, backgroundRow, idleRow]) {
            const slot = r.reveal(agent)
            if (!slot) continue
            revealTimer.row = r
            revealTimer.agent = agent
            revealTimer.restart()  // after a folded row has been laid out
            return true
        }
        return false
    }
    Timer {
        id: revealTimer
        property var row: null
        property string agent
        interval: 60
        onTriggered: {
            // Again now the row is laid out (it may have been folded). The
            // card may have changed rows meanwhile: then once more, anywhere.
            let slot = row ? row.reveal(agent) : null
            row = null
            if (!slot) {
                for (const r of [needsRow, runningRow, backgroundRow, idleRow]) {
                    slot = r.reveal(agent)
                    if (slot) break
                }
            }
            if (!slot) {
                toastBox.show(qsTr("%1's card has left the board.").arg(agent))
                return
            }
            const pos = slot.mapToItem(grid.contentItem, 0, 0)
            grid.contentY = Math.max(0, Math.min(grid.contentHeight - grid.height, pos.y - 10))
            slot.flash()
        }
    }
    Shortcut { sequence: "Ctrl+N"; context: Qt.ApplicationShortcut; enabled: !win.overlayOpen; onActivated: newAgentDialog.open() }
    Shortcut { sequence: "Ctrl+S"; context: Qt.ApplicationShortcut; enabled: !win.overlayOpen; onActivated: storiesDialog.open() }
    Shortcut { sequence: "Ctrl+T"; context: Qt.ApplicationShortcut; enabled: !win.overlayOpen && backend.team.available; onActivated: teamDialog.open() }
    Shortcut { sequence: "Ctrl+E"; context: Qt.ApplicationShortcut; enabled: !win.overlayOpen && backend.tech.available; onActivated: techDialog.open() }
    Shortcut { sequence: "Ctrl+O"; context: Qt.ApplicationShortcut; enabled: !win.overlayOpen && backend.scout.available; onActivated: scoutDialog.open() }
    Shortcut { sequence: "Ctrl+D"; context: Qt.ApplicationShortcut; enabled: !win.overlayOpen; onActivated: decisionsDialog.open() }
    Shortcut { sequence: "Ctrl+I"; context: Qt.ApplicationShortcut; enabled: !win.overlayOpen; onActivated: linksDialog.open() }
    Shortcut { sequence: "J"; context: Qt.ApplicationShortcut; enabled: !win.typing() && !win.overlayOpen; onActivated: focusOrder.moveOpen(win.currentBlock(), 1) }
    Shortcut { sequence: "K"; context: Qt.ApplicationShortcut; enabled: !win.typing() && !win.overlayOpen; onActivated: focusOrder.moveOpen(win.currentBlock(), -1) }
    // From nowhere in particular (the grid), ↓/↑ start the walk too.
    onActiveChanged: backend.windowActive = active
    Component.onCompleted: backend.windowActive = active
    Connections {
        target: backend
        function onRaiseRequested(agent) {
            if (win.visibility === Window.Minimized) win.showNormal()
            else win.show()
            win.raise()
            win.requestActivate()
            // On the card it was about: its first open question.
            const block = focusOrder.ordered().find(b => b.agent === agent && !b.answered)
            if (block) block.takeFocus()
        }
    }
    Shortcut { sequence: "Ctrl+L"; context: Qt.ApplicationShortcut; onActivated: input.forceActiveFocus() }
    Shortcut { sequence: "Ctrl+R"; context: Qt.ApplicationShortcut; onActivated: backend.retryNow() }
    Shortcut { sequence: "Ctrl+B"; context: Qt.ApplicationShortcut; onActivated: sessionPanel.toggle() }

    // Asks before closing an agent's session (PROTOCOL.md 6.2).
    function askClose(agent, label, live) {
        closeDialog.agent = agent
        closeDialog.label = label
        closeDialog.running = live === "working" || live === "blocked"
        closeDialog.tasks = backend.backgroundTasks(agent)
        closeDialog.open()
    }
    // Esc closes overlays first; otherwise it leaves a text box for the
    // question it belongs to (so 1-9 work again), or for the card grid.
    Shortcut {
        sequence: "Esc"
        context: Qt.ApplicationShortcut
        onActivated: {
            if (win.overlayOpen) {
                if (techDialog.closeInner()) return
                if (decisionsDialog.opened && decisionsDialog.closeInner()) return
                win.helpVisible = false
                pendingPopup.close()
                closeDialog.close()
                peekDrawer.close()
                newAgentDialog.close()
                phoneDialog.close()
                storiesDialog.close()
                teamDialog.close()
                techDialog.close()
                scoutDialog.close()
                decisionsDialog.close()
                linksDialog.close()
                return
            }
            let item = win.activeFocusItem ? win.activeFocusItem.parent : null
            while (item && item.takeFocus === undefined) item = item.parent
            if (item) item.takeFocus()
            else grid.forceActiveFocus()
        }
    }

    // Tab walks the questions in card order (needs_you first), whatever
    // column a card landed in, and then on to the message box.
    // The question (and whether its note) that last had the focus, so a card
    // moving to another row keeps it (v0.5).
    property var focusMemo: null
    // The agent whose card title is being edited ("" for none).
    property string editingTitle: ""
    // True when nothing the user works in has the focus any more, e.g. after
    // the focused card was made anew in another row.
    function focusLost() {
        let item = win.activeFocusItem
        if (!item || item === grid) return true
        for (; item; item = item.parent)
            if (item === grid.contentItem || item === input || item === sessionPanel || item === Overlay.overlay)
                return false
        return true
    }

    QtObject {
        id: focusOrder
        property var blocks: []
        function add(block) { blocks.push(block) }
        function remove(block) {
            const at = blocks.indexOf(block)
            if (at >= 0) blocks.splice(at, 1)
        }
        function ordered() {
            return blocks.filter(b => b.visible)
                         .sort((a, b) => a.cardIndex - b.cardIndex || a.questionIndex - b.questionIndex)
        }
        // Only questions still waiting for an answer, across every card.
        // Wraps around: a card that just moved rows (its last answer sent)
        // doesn't hide the open questions before it.
        function moveOpen(from, step) {
            const list = ordered()
            const n = list.length
            const start = from ? list.indexOf(from) : (step > 0 ? -1 : n)
            for (let i = 1; i <= n; ++i) {
                const at = ((start + step * i) % n + n) % n
                if (list[at] !== from && !list[at].answered) {
                    list[at].takeFocus()
                    return
                }
            }
            win.toast(from && !from.answered ? qsTr("This is the only open question")
                      : backend.cards.openTotal > 0 ? qsTr("The open questions are in collapsed rows")
                      : qsTr("No open questions"))
        }
        function move(from, step) {
            const list = ordered()
            const at = from ? list.indexOf(from) : -1
            const next = at < 0 ? (step > 0 ? list[0] : list[list.length - 1]) : list[at + step]
            if (next) next.takeFocus()
            else input.forceActiveFocus()
        }
    }

    Connections {
        target: backend
        function onNotice(message) { toastBox.show(message) }
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // Header: master's live status and what is still on its way.
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 54
                color: theme.surfaceDark

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    spacing: 12

                    Text {
                        text: "Herdr Master"
                        color: theme.brightForeground
                        font.pixelSize: 17
                        font.weight: Font.DemiBold
                    }
                    Rectangle { width: 1; height: 22; color: Qt.alpha(theme.foreground, 0.1) }
                    StatusDot { status: backend.masterStatus === "offline" ? "unknown" : backend.masterStatus }
                    Text {
                        text: qsTr("%1 · %2").arg(backend.target).arg(win.masterText(backend.masterStatus))
                        color: backend.masterStatus === "blocked" ? theme.red : theme.foreground
                        font.pixelSize: 13
                    }
                    Rectangle {
                        visible: backend.testTarget
                        implicitWidth: testLabel.implicitWidth + 12
                        implicitHeight: 20
                        radius: Math.min(4, theme.radius)
                        color: Qt.alpha(theme.yellow, 0.2)
                        Text {
                            id: testLabel
                            anchors.centerIn: parent
                            text: qsTr("TEST TARGET")
                            color: theme.yellow
                            font.pixelSize: 11
                            font.weight: Font.Bold
                        }
                    }

                    Item { Layout.fillWidth: true }

                    Text {
                        visible: backend.cards.needsYouCount > 0
                        text: qsTr("%n need you", "", backend.cards.needsYouCount)
                        color: theme.accent
                        font.pixelSize: 13
                        font.weight: Font.Medium
                    }
                    Text {
                        visible: backend.cards.openTotal > 0
                        text: qsTr("%n open questions", "", backend.cards.openTotal)
                        color: theme.foreground
                        font.pixelSize: 13
                    }
                    // Today's estimated cost of every agent (v0.9).
                    Text {
                        visible: backend.costs.todayTokens > 0
                        text: qsTr("≈ $%1 today").arg(backend.costs.todayTotal.toFixed(2)) + (backend.costs.todayUnpriced > 0 ? " +?" : "")
                        color: theme.muted
                        font.pixelSize: 13
                        HoverHandler { id: totalHover }
                        ToolTip.visible: totalHover.hovered
                        ToolTip.text: qsTr("Every agent's tokens today, at Anthropic's API list prices. An estimate: a subscription bills differently.")
                                      + (backend.costs.todayUnpriced > 0 ? "\n" + qsTr("+? %1 tokens of models without a known price are left out; the cards name them.").arg(backend.costs.todayUnpriced) : "")
                    }
                    // Decisions (v0.18): what waits on the user, with how many.
                    Button {
                        id: decisionsButton
                        text: qsTr("Decisions")
                        flat: true
                        font.pixelSize: 13
                        font.capitalization: Font.MixedCase
                        implicitHeight: 36
                        rightPadding: decisionsBadge.visible ? decisionsBadge.width + 14 : leftPadding
                        focusPolicy: Qt.NoFocus
                        Accessible.name: qsTr("Top decisions, %1 waiting").arg(backend.decisions.count)
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Everything waiting on you, most pressing first: card questions, Tech requests, Scout deadlines (Ctrl+D)")
                        onClicked: decisionsDialog.open()
                        Rectangle {
                            id: decisionsBadge
                            visible: backend.decisions.count > 0
                            anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                            width: Math.max(18, decisionsBadgeText.implicitWidth + 10)
                            height: 18
                            radius: 9
                            color: backend.decisions.blockerCount > 0 ? theme.red : theme.accent
                            Text {
                                id: decisionsBadgeText
                                anchors.centerIn: parent
                                text: backend.decisions.count
                                color: backend.decisions.blockerCount > 0 ? theme.brightForeground : theme.accentForeground
                                font.pixelSize: 11
                                font.weight: Font.Bold
                            }
                        }
                    }
                    Button {
                        text: qsTr("Stories")
                        flat: true
                        font.pixelSize: 13
                        font.capitalization: Font.MixedCase
                        implicitHeight: 36
                        focusPolicy: Qt.NoFocus
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("The workspace's stories: filter, read, change a status, start an agent (Ctrl+S)")
                        onClicked: storiesDialog.open()
                    }
                    // The team (v0.13): only with a team.json.
                    Button {
                        visible: backend.team.available
                        text: qsTr("Team")
                        flat: true
                        font.pixelSize: 13
                        font.capitalization: Font.MixedCase
                        implicitHeight: 36
                        focusPolicy: Qt.NoFocus
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Who does what: the roles by department, and who holds them (Ctrl+T)")
                        onClicked: teamDialog.open()
                    }
                    // Tech watch (v0.14): the agents' technology requests,
                    // with how many wait for a decision.
                    Button {
                        id: techButton
                        visible: backend.tech.available
                        text: qsTr("Tech")
                        flat: true
                        font.pixelSize: 13
                        font.capitalization: Font.MixedCase
                        implicitHeight: 36
                        rightPadding: techBadge.visible ? techBadge.width + 14 : leftPadding
                        focusPolicy: Qt.NoFocus
                        Accessible.name: qsTr("Tech, %n waiting for a decision", "", backend.tech.proposedCount)
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Technology the agents propose, and why: approve, decline or ask more (Ctrl+E)")
                                      + (backend.tech.problems.length > 0 ? "\n" + qsTr("%n request files couldn't be read: see the Tech view.", "", backend.tech.problems.length) : "")
                        onClicked: techDialog.open()
                        Rectangle {
                            id: techBadge
                            // A count, or "!" when request files couldn't be read.
                            readonly property bool trouble: backend.tech.problems.length > 0
                            visible: backend.tech.proposedCount > 0 || trouble
                            anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                            width: Math.max(18, badgeText.implicitWidth + 10)
                            height: 18
                            radius: 9
                            color: trouble && backend.tech.proposedCount === 0 ? theme.red : theme.accent
                            Text {
                                id: badgeText
                                anchors.centerIn: parent
                                text: backend.tech.proposedCount > 0 ? backend.tech.proposedCount : "!"
                                color: theme.accentForeground
                                font.pixelSize: 11
                                font.weight: Font.Bold
                            }
                        }
                    }
                    // Scout (v0.15): opportunities to triage; the badge counts
                    // alerts since the tab was last opened.
                    Button {
                        id: scoutButton
                        visible: backend.scout.available
                        text: qsTr("Scout")
                        flat: true
                        font.pixelSize: 13
                        font.capitalization: Font.MixedCase
                        implicitHeight: 36
                        rightPadding: scoutBadge.visible ? scoutBadge.width + 14 : leftPadding
                        focusPolicy: Qt.NoFocus
                        Accessible.name: qsTr("Scout, %n new alerts", "", backend.scout.unreadCount)
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Opportunities the scout agent found: events, grants, programs and more (Ctrl+O)")
                                      + (backend.scout.unreadCount > 0 ? "\n" + qsTr("%n new alerts", "", backend.scout.unreadCount) : "")
                                      + (backend.scout.problems.length > 0 ? "\n" + qsTr("%n opportunity files couldn't be read: see the Scout view.", "", backend.scout.problems.length) : "")
                        onClicked: scoutDialog.open()
                        Rectangle {
                            id: scoutBadge
                            readonly property bool trouble: backend.scout.problems.length > 0
                            visible: backend.scout.unreadCount > 0 || trouble
                            anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                            width: Math.max(18, scoutBadgeText.implicitWidth + 10)
                            height: 18
                            radius: 9
                            color: trouble && backend.scout.unreadCount === 0 ? theme.red : theme.accent
                            Text {
                                id: scoutBadgeText
                                anchors.centerIn: parent
                                text: backend.scout.unreadCount > 0 ? backend.scout.unreadCount : "!"
                                color: theme.accentForeground
                                font.pixelSize: 11
                                font.weight: Font.Bold
                            }
                        }
                    }
                    // Links (v0.18): running services, the tailnet, saved links.
                    Button {
                        text: qsTr("Links")
                        flat: true
                        font.pixelSize: 13
                        font.capitalization: Font.MixedCase
                        implicitHeight: 36
                        focusPolicy: Qt.NoFocus
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Services running here, what the phone can reach over Tailscale, and saved links, each with a live dot (Ctrl+I)")
                        onClicked: linksDialog.open()
                    }
                    Button {
                        text: qsTr("+ New agent")
                        flat: true
                        font.pixelSize: 13
                        font.capitalization: Font.MixedCase
                        implicitHeight: 36
                        focusPolicy: Qt.NoFocus
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Ask %1 to start a new agent (Ctrl+N)").arg(backend.target)
                        onClicked: newAgentDialog.open()
                    }
                    // Phone access over Tailscale (v0.10): muted while off,
                    // red while on but not reachable.
                    Button {
                        text: "📱"
                        flat: true
                        implicitWidth: 36
                        implicitHeight: 36
                        focusPolicy: Qt.NoFocus
                        opacity: backend.phone.enabled ? 1 : 0.45
                        Material.foreground: backend.phone.enabled && !backend.phone.reachable ? theme.red : theme.foreground
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Phone access: %1").arg(backend.phone.status)
                        onClicked: phoneDialog.open()
                        Rectangle {
                            visible: backend.phone.enabled
                            width: 7; height: 7; radius: 3.5
                            anchors { right: parent.right; top: parent.top; margins: 6 }
                            color: backend.phone.reachable ? theme.green : theme.red
                        }
                    }
                    // Desktop notifications on or off (v0.8).
                    Button {
                        visible: backend.notificationsAvailable
                        text: backend.notifications ? "🔔" : "🔕"
                        flat: true
                        implicitWidth: 36
                        implicitHeight: 36
                        focusPolicy: Qt.NoFocus
                        Material.foreground: backend.notifications ? theme.foreground : theme.muted
                        ToolTip.visible: hovered
                        ToolTip.text: backend.notifications ? qsTr("Desktop notifications are on (not while this window has the focus, or in Do Not Disturb). Click to turn them off.")
                                                            : qsTr("Desktop notifications are off. Click to turn them on.")
                        // The backend says on/off, or why it couldn't be kept.
                        onClicked: backend.notifications = !backend.notifications
                    }
                    Button {
                        id: pendingButton
                        text: backend.pendingCount > 0 ? qsTr("%n undelivered", "", backend.pendingCount)
                                                       : qsTr("All delivered")
                        flat: true
                        font.pixelSize: 13
                        font.capitalization: Font.MixedCase
                        implicitHeight: 36
                        focusPolicy: Qt.NoFocus
                        Material.foreground: backend.pendingCount > 0 ? theme.yellow : theme.muted
                        onClicked: pendingPopup.opened ? pendingPopup.close() : pendingPopup.open()
                    }
                    Button {
                        text: "?"
                        flat: true
                        implicitWidth: 36
                        implicitHeight: 36
                        focusPolicy: Qt.NoFocus
                        Material.foreground: theme.muted
                        onClicked: win.helpVisible = !win.helpVisible
                    }
                }
            }

            // Staging locks (v0.8).
            // Decisions (v0.18): the most pressing one, always in sight.
            Rectangle {
                id: decisionStrip
                // The first of the top 5 (none when only later ones are left).
                readonly property var first: backend.decisions.count > 0 ? backend.decisions.items[0] : null
                Layout.fillWidth: true
                visible: first !== null
                implicitHeight: 34
                color: first && first.priority === "blocker" ? Qt.alpha(theme.red, 0.16) : Qt.alpha(theme.accent, 0.10)
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    spacing: 10
                    Text {
                        text: backend.decisions.count === 1 ? qsTr("1 top decision") : qsTr("%1 top decisions").arg(backend.decisions.count)
                        color: decisionStrip.first && decisionStrip.first.priority === "blocker" ? theme.red : theme.accent
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Text {
                        Layout.fillWidth: true
                        text: decisionStrip.first ? qsTr("First: %1: %2").arg(decisionStrip.first.label).arg(decisionStrip.first.text) : ""
                        textFormat: Text.PlainText
                        color: theme.foreground
                        font.pixelSize: 13
                        elide: Text.ElideRight
                    }
                    Button {
                        text: qsTr("Open (Ctrl+D)")
                        flat: true
                        font.pixelSize: 12
                        font.capitalization: Font.MixedCase
                        implicitHeight: 30
                        focusPolicy: Qt.NoFocus
                        onClicked: decisionsDialog.open()
                    }
                }
            }
            LockBanner { Layout.fillWidth: true }
            // While you were away (v0.9).
            AwayDigest {
                Layout.fillWidth: true
                Layout.margins: visible ? 10 : 0
            }

            // Problems that need saying: herdr down, a card that didn't parse,
            // the outbox not writable, delivery failing.
            Rectangle {
                Layout.fillWidth: true
                visible: bannerText.text !== ""
                implicitHeight: Math.max(bannerText.implicitHeight + 16, startServer.visible ? startServer.implicitHeight + 12 : 0)
                color: Qt.alpha(backend.appendError !== "" ? theme.red : theme.yellow, 0.14)
                // herdr down: start its server from here (v0.7.0).
                ChoiceButton {
                    id: startServer
                    // Not while herdr isn't even installed (the setup banner says so).
                    visible: backend.serverDown && !(backend.setup.active && backend.setup.claude === "noherdr")
                    anchors.right: parent.right
                    anchors.rightMargin: 14
                    anchors.top: parent.top
                    anchors.topMargin: 6
                    primary: true
                    enabled: !backend.serverStarting
                    text: backend.serverStarting ? qsTr("Starting…") : qsTr("Start herdr server")
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("systemctl --user start herdr-server (or herdr server, if there is no service)")
                    onClicked: backend.startServer()
                }
                Text {
                    id: bannerText
                    x: 18
                    y: 8
                    width: parent.width - 36 - (startServer.visible ? startServer.width + 14 : 0)
                    wrapMode: Text.Wrap
                    color: backend.appendError !== "" ? theme.red : theme.yellow
                    font.pixelSize: 13
                    text: {
                        const lines = []
                        if (backend.appendError !== "")
                            lines.push(qsTr("Could not save your message, so it was not sent: %1").arg(backend.appendError))
                        if (!backend.herdrAvailable && backend.herdrError !== ""
                            && !(backend.setup.active && backend.setup.claude === "noherdr"))
                            lines.push(qsTr("%1. Status dots are off; messages wait in the outbox and are retried.").arg(backend.herdrError))
                        if (backend.pendingCount > 0 && backend.deliveryError !== "")
                            lines.push(qsTr("Delivery to %1 failed: %2. Retrying every 10 s (Ctrl+R retries now).").arg(backend.target).arg(backend.deliveryError))
                        if (backend.cards.error !== "")
                            lines.push(qsTr("Card file problem: %1").arg(backend.cards.error))
                        return lines.join("\n")
                    }
                }
            }

            // A new user's one-time Claude Code setup (v0.12): log in, and
            // trust master's folder, before a first master can start there.
            Rectangle {
                id: setupBanner
                readonly property string claudeState: backend.setup.claude
                // Not once master runs (a --setup install whose master lives elsewhere).
                visible: backend.setup.active && claudeState !== "ok" && claudeState !== "checking"
                         && (claudeState === "files" || backend.masterStatus === "gone" || backend.masterStatus === "offline"
                             || backend.keeper.holdsMessages)
                Layout.fillWidth: true
                implicitHeight: setupRow.implicitHeight + 16
                color: Qt.alpha(theme.accent, 0.14)
                RowLayout {
                    id: setupRow
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    spacing: 12
                    Text {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.brightForeground
                        font.pixelSize: 13
                        text: (setupBanner.claudeState === "missing" || setupBanner.claudeState === "noherdr") && backend.setup.terminalOpen
                              ? qsTr("In the new terminal: type your password to install %1. This banner goes away by itself.").arg(backend.setup.missingPackages.join(" and "))
                              : setupBanner.claudeState === "missing" || setupBanner.claudeState === "noherdr" || setupBanner.claudeState === "files" ? backend.setup.detail
                              : setupBanner.claudeState === "herdrerror" ? qsTr("herdr is installed but doesn't answer: %1").arg(backend.setup.detail)
                              : setupBanner.claudeState === "error" ? qsTr("Can't tell whether Claude Code is logged in: %1").arg(backend.setup.detail)
                              : backend.setup.terminalOpen
                                ? (setupBanner.claudeState === "login"
                                   ? qsTr("In the new terminal: pick a theme and log in to Claude. Then say yes to trusting the folder, and type /exit. This banner goes away by itself.")
                                   : qsTr("Almost there: in the terminal, say yes to trusting %1, then type /exit.").arg(backend.setup.masterDir))
                              : setupBanner.claudeState === "login"
                                ? qsTr("One last step: Claude Code needs you to log in once. Master starts as soon as you have.")
                                : qsTr("One last step: Claude Code must trust master's folder (%1) once.").arg(backend.setup.masterDir)
                    }
                    ChoiceButton {
                        visible: setupBanner.claudeState === "login" || setupBanner.claudeState === "trust"
                        primary: !backend.setup.terminalOpen
                        text: backend.setup.terminalOpen ? qsTr("Open the terminal again") : qsTr("Set up Claude…")
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Opens a terminal running claude in %1").arg(backend.setup.masterDir)
                        onClicked: backend.setup.openClaude()
                    }
                    ChoiceButton {
                        visible: (setupBanner.claudeState === "missing" || setupBanner.claudeState === "noherdr")
                                 && backend.setup.missingPackages.length > 0
                        primary: !backend.setup.terminalOpen
                        text: backend.setup.terminalOpen ? qsTr("Run the install again") : qsTr("Install %1…").arg(backend.setup.missingPackages.join(" + "))
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Opens a terminal running: sudo pacman -S --needed %1").arg(backend.setup.missingPackages.join(" "))
                        onClicked: backend.setup.installMissing()
                    }
                    ChoiceButton {
                        visible: setupBanner.claudeState === "error" || setupBanner.claudeState === "missing"
                                 || setupBanner.claudeState === "noherdr" || setupBanner.claudeState === "files"
                                 || setupBanner.claudeState === "herdrerror"
                        text: qsTr("Check again")
                        onClicked: backend.setup.check()
                    }
                }
            }

            // Not blocking, but worth knowing (v0.12.2): e.g. an old herdr.
            Rectangle {
                visible: backend.setup.active && backend.setup.warning !== ""
                Layout.fillWidth: true
                implicitHeight: warningText.implicitHeight + 16
                color: Qt.alpha(theme.accent, 0.10)
                Text {
                    id: warningText
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    verticalAlignment: Text.AlignVCenter
                    wrapMode: Text.Wrap
                    color: theme.brightForeground
                    font.pixelSize: 13
                    text: backend.setup.warning
                }
            }

            // Master being brought back, or why it couldn't be (v0.7.0).
            Rectangle {
                id: serverBanner
                readonly property string keeperState: backend.keeper.state
                readonly property bool working: keeperState === "resuming" || keeperState === "starting"
                visible: keeperState !== ""
                Layout.fillWidth: true
                implicitHeight: bannerRow.implicitHeight + 16
                color: (keeperState !== "" && !working) ? Qt.alpha(theme.red, 0.16) : Qt.alpha(theme.accent, 0.12)
                RowLayout {
                    id: bannerRow
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    spacing: 12
                    Text {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.brightForeground
                        font.pixelSize: 13
                        text: serverBanner.keeperState === "resuming" ? qsTr("master isn't running: resuming its last session…")
                              : serverBanner.keeperState === "starting" ? qsTr("Starting master for the first time: a Claude session in the “🎩 master” workspace…")
                              : serverBanner.keeperState
                    }
                    // The message may say Claude Code is still asking something.
                    ChoiceButton {
                        visible: backend.setup.active && serverBanner.keeperState !== "" && !serverBanner.working
                                 && !backend.keeper.conflict
                        text: qsTr("Set up Claude…")
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Opens a terminal running claude in %1").arg(backend.setup.masterDir)
                        onClicked: backend.setup.openClaude()
                    }
                    ChoiceButton {
                        visible: serverBanner.keeperState !== "" && !serverBanner.working
                        // In a conflict there's nothing to retry, only to look again after a rename.
                        text: backend.keeper.conflict ? qsTr("Check again") : qsTr("Retry")
                        onClicked: backend.keeper.retry()
                    }
                }
            }

            // A newer user-level build is installed (v0.8).
            Rectangle {
                id: updateBanner
                property string dismissed: ""
                visible: backend.updater.available && dismissed !== backend.updater.stamp
                Layout.fillWidth: true
                implicitHeight: updateRow.implicitHeight + 14
                color: Qt.alpha(theme.green, 0.13)
                RowLayout {
                    id: updateRow
                    anchors.fill: parent
                    anchors.leftMargin: 18
                    anchors.rightMargin: 14
                    spacing: 10
                    Text {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.brightForeground
                        font.pixelSize: 13
                        text: backend.updater.version !== ""
                              ? qsTr("Update available: %1 is installed. Relaunch to use it; drafts and the outbox are kept.").arg(backend.updater.version)
                              : qsTr("Update available: a newer build is installed. Relaunch to use it; drafts and the outbox are kept.")
                    }
                    ChoiceButton {
                        text: qsTr("Later")
                        enabled: !backend.updater.relaunching
                        onClicked: updateBanner.dismissed = backend.updater.stamp
                    }
                    ChoiceButton {
                        primary: true
                        enabled: !backend.updater.relaunching
                        text: backend.updater.relaunching ? qsTr("Relaunching…") : qsTr("Relaunch")
                        onClicked: backend.updater.relaunch()
                    }
                }
            }

            // Closed sessions on the left, the cards beside them.
            RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            SessionPanel {
                id: sessionPanel
                Layout.fillHeight: true
                Layout.preferredWidth: implicitWidth
            }

            // The cards in three rows: running, background running, idle.
            Flickable {
                id: grid
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.margins: 14
                clip: true
                contentHeight: rows.implicitHeight + 8
                boundsBehavior: Flickable.StopAtBounds
                focus: true
                activeFocusOnTab: false
                Keys.onTabPressed: event => { focusOrder.move(null, 1); event.accepted = true }
                Keys.onBacktabPressed: event => { focusOrder.move(null, -1); event.accepted = true }
                // Not from a text box (↑/↓ it doesn't use come up here) or
                // behind an overlay.
                Keys.onDownPressed: event => { event.accepted = !win.typing() && !win.overlayOpen; if (event.accepted) focusOrder.moveOpen(null, 1) }
                Keys.onUpPressed: event => { event.accepted = !win.typing() && !win.overlayOpen; if (event.accepted) focusOrder.moveOpen(null, -1) }
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                // Keeps the focused question in view while tabbing: sideways
                // in its row, then up or down on the page.
                Connections {
                    target: win
                    function onActiveFocusItemChanged() {
                        const item = win.activeFocusItem
                        if (!item || !grid.contentItem || !item.parent) return
                        let p = item
                        while (p && p !== grid.contentItem) p = p.parent
                        if (!p) return
                        let card = item
                        while (card && card.rowFlick === undefined) card = card.parent
                        if (card && card.rowFlick) {
                            const f = card.rowFlick
                            const x = card.mapToItem(f.contentItem, 0, 0).x
                            if (x < f.contentX)
                                f.contentX = Math.max(0, x - 14)
                            else if (x + card.width > f.contentX + f.width)
                                f.contentX = Math.min(Math.max(0, f.contentWidth - f.width), x + card.width - f.width + 14)
                        }
                        const pos = item.mapToItem(grid.contentItem, 0, 0)
                        if (pos.y < grid.contentY)
                            grid.contentY = Math.max(0, pos.y - 10)
                        else if (pos.y + item.height > grid.contentY + grid.height)
                            grid.contentY = Math.min(grid.contentHeight - grid.height, pos.y + item.height - grid.height + 10)
                    }
                }

                ColumnLayout {
                    id: rows
                    width: grid.width
                    spacing: 18
                    visible: backend.cards.count > 0
                    CardRow {
                        id: needsRow
                        Layout.fillWidth: true
                        key: "needs"
                        sectionIndex: 0
                        title: qsTr("Needs you")
                        placeholder: qsTr("No agent is waiting for your answer.")
                        model: backend.needsCards
                        tone: theme.accent
                    }
                    CardRow {
                        id: runningRow
                        Layout.fillWidth: true
                        key: "running"
                        sectionIndex: 1
                        title: qsTr("Running")
                        placeholder: qsTr("No agent is working right now.")
                        model: backend.runningCards
                        tone: theme.green
                    }
                    CardRow {
                        id: backgroundRow
                        Layout.fillWidth: true
                        key: "background"
                        sectionIndex: 2
                        title: qsTr("Background running")
                        placeholder: qsTr("No agent has background tasks.")
                        model: backend.backgroundCards
                        tone: theme.yellow
                    }
                    CardRow {
                        id: idleRow
                        Layout.fillWidth: true
                        key: "idle"
                        sectionIndex: 3
                        title: qsTr("Idle")
                        placeholder: qsTr("No idle agents.")
                        model: backend.idleCards
                        tone: theme.muted
                    }
                }

                // Empty state.
                ColumnLayout {
                    parent: grid
                    visible: backend.cards.count === 0
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 40, 520)
                    spacing: 10
                    Text {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        text: backend.cards.folderExists ? qsTr("No cards yet") : qsTr("No cards folder yet")
                        color: theme.brightForeground
                        font.pixelSize: 20
                        font.weight: Font.Medium
                    }
                    Text {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        text: qsTr("Master writes one card per agent into %1. They appear here as soon as it does. You can still talk to master below.").arg(backend.cards.folder)
                        color: theme.muted
                        font.pixelSize: 13
                    }
                }
            }

            }

            // General input: talk to master.
            Rectangle {
                id: generalBox
                Layout.fillWidth: true
                implicitHeight: Math.min(220, Math.max(backend.draftRevision >= 0 && backend.images("general").length > 0 ? 86 : 62,
                                                      input.implicitHeight + 38))
                ImageDropArea {
                    anchors.fill: parent
                    key: "general"
                }
                color: theme.surfaceDark

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    anchors.leftMargin: 18
                    spacing: 10

                    AttachmentChips {
                        key: "general"
                        Layout.maximumWidth: 280
                        Layout.alignment: Qt.AlignVCenter
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        radius: Math.min(6, theme.radius)
                        color: Qt.alpha(theme.foreground, 0.04)
                        border.width: input.activeFocus ? 2 : 1
                        border.color: input.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.12)

                        Flickable {
                            id: inputFlick
                            anchors.fill: parent
                            anchors.margins: 8
                            clip: true
                            contentHeight: input.implicitHeight
                            boundsBehavior: Flickable.StopAtBounds
                            TextEdit {
                                id: input
                                onActiveFocusChanged: if (activeFocus) win.focusMemo = null
                                width: inputFlick.width
                                wrapMode: TextEdit.Wrap
                                font.pixelSize: 14
                                color: theme.brightForeground
                                selectionColor: theme.accent
                                selectedTextColor: theme.accentForeground
                                selectByMouse: true
                                activeFocusOnTab: true
                                text: backend.draft("general")
                                onTextChanged: backend.setDraft("general", text)
                                onCursorRectangleChanged: {
                                    if (cursorRectangle.y < inputFlick.contentY)
                                        inputFlick.contentY = cursorRectangle.y
                                    else if (cursorRectangle.y + cursorRectangle.height > inputFlick.contentY + inputFlick.height)
                                        inputFlick.contentY = cursorRectangle.y + cursorRectangle.height - inputFlick.height
                                }
                                Keys.onPressed: event => {
                                    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                                            && !(event.modifiers & Qt.ShiftModifier)) {
                                        event.accepted = true
                                        win.sendGeneral()
                                    } else if (event.matches(StandardKey.Paste) && backend.pasteImage("general")) {
                                        event.accepted = true
                                    }
                                }
                                Connections {
                                    target: backend
                                    function onDraftsChanged() {
                                        const saved = backend.draft("general")
                                        if (input.text !== saved) input.text = saved
                                    }
                                }
                                Keys.onEscapePressed: grid.forceActiveFocus()
                                Keys.onTabPressed: event => { focusOrder.move(null, 1); event.accepted = true }
                                Keys.onBacktabPressed: event => { focusOrder.move(null, -1); event.accepted = true }
                                Text {
                                    visible: input.text === "" && input.preeditText === ""
                                    width: parent.width
                                    elide: Text.ElideRight
                                    text: qsTr("Message master: a question or a new task. Enter sends, Shift+Enter adds a line, Ctrl+V or drop adds images")
                                    color: theme.muted
                                    font: input.font
                                }
                            }
                        }
                    }
                    ChoiceButton {
                        text: qsTr("Send")
                        primary: true
                        implicitHeight: 38
                        enabled: input.text.trim().length > 0
                                 || (backend.draftRevision >= 0 && backend.images("general").length > 0)
                        onClicked: win.sendGeneral()
                    }
                }
            }

            // Master's last reply, to read it here.
            // Not the reply of someone else's agent that happens to be called master.
            MasterReplyPanel { inputHeight: generalBox.height; visible: !backend.keeper.conflict }
        }
    }

    function sendGeneral() {
        if (backend.sendGeneral(input.text)) {
            input.text = ""
            toastBox.show(qsTr("Queued for %1").arg(backend.target))
        }
    }

    function toast(message) { toastBox.show(message) }

    // Undelivered messages, oldest first.
    Popup {
        id: pendingPopup
        x: win.width - width - 14
        y: 58
        width: Math.min(560, win.width - 28)
        padding: 14
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.surface
            radius: Math.min(8, theme.radius)
            border.color: Qt.alpha(theme.foreground, 0.1)
        }
        contentItem: ColumnLayout {
            spacing: 8
            Text {
                text: backend.pendingCount > 0 ? qsTr("Waiting to reach %1").arg(backend.target)
                                               : qsTr("Every message reached %1").arg(backend.target)
                color: theme.brightForeground
                font.pixelSize: 14
                font.weight: Font.Medium
            }
            Repeater {
                model: backend.pendingMessages
                delegate: ColumnLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 2
                    Text {
                        Layout.fillWidth: true
                        text: modelData.message
                        color: theme.foreground
                        font.family: "monospace"
                        font.pixelSize: 12
                        wrapMode: Text.WrapAnywhere
                        maximumLineCount: 4
                        elide: Text.ElideRight
                    }
                    Text {
                        visible: modelData.error !== ""
                        text: modelData.error
                        color: theme.yellow
                        font.pixelSize: 11
                    }
                }
            }
            Button {
                visible: backend.pendingCount > 0
                text: qsTr("Retry now")
                onClicked: backend.retryNow()
            }
        }
    }

    Popup {
        id: closeDialog
        property string agent
        property string label
        property bool running: false
        // Background shells: listed in red, and Cancel is the default.
        property var tasks: []
        readonly property bool risky: running || tasks.length > 0
        anchors.centerIn: parent
        width: Math.min(460, win.width - 40)
        modal: true
        focus: true
        padding: 20
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.surface
            radius: Math.min(10, theme.radius)
            border.color: closeDialog.risky ? theme.red : Qt.alpha(theme.foreground, 0.15)
            border.width: closeDialog.risky ? 2 : 1
        }
        onOpened: (tasks.length > 0 ? cancelClose : confirmClose).forceActiveFocus()
        Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
        contentItem: ColumnLayout {
            spacing: 12
            Text {
                Layout.fillWidth: true
                text: qsTr("Close %1?").arg(closeDialog.label)
                color: theme.brightForeground
                font.pixelSize: 17
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
            Text {
                Layout.fillWidth: true
                visible: closeDialog.running
                text: qsTr("It's running and will be interrupted.")
                color: theme.red
                font.pixelSize: 14
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
            ColumnLayout {
                Layout.fillWidth: true
                visible: closeDialog.tasks.length > 0
                spacing: 4
                Text {
                    Layout.fillWidth: true
                    text: qsTr("%n background tasks are running. Closing will stop them:", "", closeDialog.tasks.length)
                    color: theme.red
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                }
                Repeater {
                    model: closeDialog.tasks
                    delegate: Text {
                        required property string modelData
                        Layout.fillWidth: true
                        text: "• " + modelData
                        color: theme.red
                        font.pixelSize: 12
                        font.family: "monospace"
                        wrapMode: Text.WrapAnywhere
                        maximumLineCount: 2
                        elide: Text.ElideRight
                    }
                }
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("Claude exits and its pane closes. The session is kept in the side panel, where one click resumes it.")
                color: theme.foreground
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                ChoiceButton {
                    id: cancelClose
                    text: qsTr("Cancel")
                    hint: closeDialog.tasks.length > 0 ? "↵" : ""
                    primary: closeDialog.tasks.length > 0
                    focusPolicy: Qt.StrongFocus
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: closeDialog.close()
                }
                ChoiceButton {
                    id: confirmClose
                    text: closeDialog.tasks.length > 0 ? qsTr("Close and stop them") : qsTr("Close session")
                    hint: closeDialog.tasks.length > 0 ? "" : "↵"
                    primary: closeDialog.tasks.length === 0
                    focusPolicy: Qt.StrongFocus
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: {
                        closeDialog.close()
                        backend.closeAgent(closeDialog.agent, closeDialog.tasks.length > 0)
                    }
                }
            }
        }
    }

    PeekDrawer { id: peekDrawer }
    NewAgentDialog { id: newAgentDialog }
    PhoneDialog { id: phoneDialog }
    StoriesDialog { id: storiesDialog }
    TeamDialog { id: teamDialog }
    TechDialog { id: techDialog }
    ScoutDialog { id: scoutDialog }
    DecisionsDialog { id: decisionsDialog }
    LinksDialog { id: linksDialog }

    // Short confirmations and local errors.
    Rectangle {
        id: toastBox
        // Above dialogs too: an error from a dialog's button (a role file
        // that's gone, an opener that failed) is said where it's seen.
        parent: Overlay.overlay
        z: 1000
        property string message
        // Longer messages stay longer, and wrap instead of leaving the window.
        function show(text) {
            message = text
            opacity = 1
            toastTimer.interval = Math.max(2600, Math.min(9000, text.length * 55))
            toastTimer.restart()
        }
        anchors.horizontalCenter: parent.horizontalCenter
        y: parent.height - 84 - height
        width: Math.min(toastText.implicitWidth, parent.width - 80) + 28
        height: toastText.height + 18
        radius: Math.min(8, theme.radius)
        color: theme.surface
        border.color: Qt.alpha(theme.foreground, 0.12)
        opacity: 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 180 } }
        Text {
            id: toastText
            anchors.centerIn: parent
            width: Math.min(implicitWidth, toastBox.parent.width - 80)
            text: toastBox.message
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            color: theme.brightForeground
            font.pixelSize: 13
        }
        Timer { id: toastTimer; interval: 2600; onTriggered: toastBox.opacity = 0 }
    }

    // Every shortcut.
    Rectangle {
        anchors.fill: parent
        visible: win.helpVisible
        color: Qt.rgba(0, 0, 0, 0.6)
        TapHandler { onTapped: win.helpVisible = false }
        Rectangle {
            anchors.centerIn: parent
            width: helpGrid.implicitWidth + 48
            height: helpGrid.implicitHeight + 48
            radius: Math.min(10, theme.radius)
            color: theme.surface
            Column {
                id: helpGrid
                anchors.centerIn: parent
                spacing: 8
                Repeater {
                    model: [
                        ["J / K  or  ↓ / ↑", qsTr("Next / previous open question, on every card")],
                        ["Tab / Shift+Tab", qsTr("Next / previous question")],
                        ["1 – 9", qsTr("Pick that option on the focused question (again to clear)")],
                        ["← / →, Space", qsTr("Move over the options; pick or toggle the one marked")],
                        ["T  or  N", qsTr("Type a note or answer on the focused question")],
                        ["Enter", qsTr("Submit every drafted answer of the card")],
                        ["Ctrl+Enter", qsTr("Submit, also from inside a note")],
                        ["Ctrl+V / drop", qsTr("Attach an image to the box you're typing in")],
                        ["/  or  Ctrl+L", qsTr("Message master")],
                        ["Enter / Shift+Enter", qsTr("Send / new line in the message box")],
                        ["Esc", qsTr("Leave a text box, then the question")],
                        ["Ctrl+R", qsTr("Retry delivery now")],
                        ["Ctrl+B", qsTr("Show or hide closed sessions")],
                        ["Ctrl+N", qsTr("Ask master for a new agent")],
                        ["Ctrl+S", qsTr("Stories")],
                        ["Ctrl+T", qsTr("Team (with a team.json)")],
                        ["Ctrl+D", qsTr("Decisions: everything waiting on you")],
                        ["Ctrl+I", qsTr("Links: running services, the tailnet, saved links")],
                        ["Ctrl+E", qsTr("Tech: the agents' technology requests")],
                        ["Ctrl+O", qsTr("Scout: opportunities to triage")],
                        ["Esc", qsTr("Close Peek")],
                        ["?", qsTr("Show or hide shortcuts")],
                        ["Q", qsTr("Quit")]
                    ]
                    delegate: Row {
                        required property var modelData
                        spacing: 24
                        Text { width: 170; text: modelData[0]; color: theme.accent; font.pixelSize: 13; font.weight: Font.Medium }
                        Text { text: modelData[1]; color: theme.foreground; font.pixelSize: 13 }
                    }
                }
            }
        }
    }
}
