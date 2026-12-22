import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One agent: master's briefing of its last run, its open questions, quick
// actions and earlier headlines. `card` carries the model roles.
Rectangle {
    id: root
    property var card
    // The row's Flickable, so focus can scroll this card into view.
    property Item rowFlick: null

    readonly property bool needsYou: card.cardState === "needs_you"
    readonly property bool gone: card.gone === true
    // Live herdr status, not the card's state field: running is "working",
    // and blocked keeps its red.
    readonly property bool running: !gone && card.liveStatus === "working"
    readonly property bool blocked: !gone && card.liveStatus === "blocked"
    // Background shells (section 8): amber when idle or done; running green
    // and blocked red still win, with the badge shown on top.
    readonly property int backgroundCount: gone ? 0 : (card.background || 0)
    readonly property bool amber: backgroundCount > 0 && !running && !blocked
    readonly property string closeError: backend.sessionsRevision >= 0 ? backend.closeError(card.agent) : ""
    // The colour that frames the card: the live status wins over needs_you,
    // which then shows as an inner accent ring (below).
    readonly property color tone: blocked ? theme.red : running ? theme.green : amber ? theme.yellow
                                : needsYou ? theme.accent : "transparent"
    readonly property bool framed: blocked || running || amber || needsYou
    property bool historyOpen: false
    readonly property string busy: backend.sessionsRevision >= 0 ? backend.sessionBusy(card.agent) : ""

    implicitHeight: body.implicitHeight + 28
    radius: Math.min(10, theme.radius)
    color: framed ? Qt.tint(theme.surface, Qt.alpha(tone, needsYou && !running && !blocked && !amber ? 0.05 : 0.08))
                  : theme.surface
    border.width: framed ? 2 : 1
    border.color: framed ? tone : Qt.alpha(theme.foreground, 0.10)
    opacity: gone ? 0.5 : 1
    Behavior on color { ColorAnimation { duration: 120 } }
    Behavior on border.color { ColorAnimation { duration: 120 } }

    // A bar across the top of a running, blocked or amber card.
    Rectangle {
        visible: root.running || root.blocked || root.amber
        x: root.border.width
        y: root.border.width
        width: parent.width - 2 * root.border.width
        height: 3
        color: root.tone
    }

    // Running, blocked or amber and also waiting on you: keep needs_you obvious.
    Rectangle {
        visible: root.needsYou && (root.running || root.blocked || root.amber)
        anchors.fill: parent
        anchors.margins: 4
        radius: Math.max(0, root.radius - 4)
        color: "transparent"
        border.width: 2
        border.color: theme.accent
    }
    Material.roundedScale: theme.radius

    // Questions with a draft that Submit would send.
    readonly property int drafted: backend.draftRevision >= 0 && backend.revision >= 0
                                   && (card.questions || []).length >= 0 ? backend.draftedCount(card.agent) : 0

    function sendTask() {
        if (backend.sendTask(root.card.agent, taskField.text))
            taskField.text = ""
    }
    // A card moved to another row is made anew: give its task box the focus
    // back if it had it and nothing else took it since.
    // Renaming: which card is being renamed lives in the window, and what is
    // typed in a draft, so a card that changes rows meanwhile stays in edit.
    readonly property bool editingTitle: win.editingTitle === root.card.agent
    property bool dying: false
    // v0.9: the live activity line, and what this agent has cost.
    readonly property var activity: running && backend.screens.revision >= 0 ? backend.screens.activity(card.agent) : ({})
    readonly property var cost: backend.costs.revision >= 0 ? backend.costs.cost(card.agent) : ({})
    property double now: Date.now()
    Timer {
        interval: 1000
        repeat: true
        triggeredOnStart: true
        running: root.running && (root.activity.elapsed || "") === "" && root.activity.since !== undefined
        onTriggered: root.now = Date.now()
    }
    function since(ms) {
        const s = Math.max(0, Math.round((root.now - ms) / 1000))
        return s < 60 ? s + "s" : s < 3600 ? Math.floor(s / 60) + "m " + (s % 60) + "s"
                                           : Math.floor(s / 3600) + "h " + Math.floor((s % 3600) / 60) + "m"
    }
    function money(v) { return v >= 100 ? "$" + Math.round(v) : v >= 0.01 || v === 0 ? "$" + v.toFixed(2) : "<$0.01" }
    function tokens(n) { return n >= 1e6 ? (n / 1e6).toFixed(1) + "M" : n >= 1e3 ? Math.round(n / 1e3) + "k" : String(n) }
    Component.onDestruction: root.dying = true
    // Master's own questions (PROTOCOL.md section 17): answered here, but
    // never closed, renamed or given a task from this card.
    readonly property bool isMaster: backend.isMasterAgent(root.card.agent)
    function startTitleEdit() {
        if (root.card.provisional || root.isMaster) return
        // Only one title at a time; the other card's typing is dropped.
        if (win.editingTitle !== "" && win.editingTitle !== root.card.agent)
            backend.setDraft("title/" + win.editingTitle, "")
        backend.setDraft("title/" + root.card.agent, root.card.label)
        win.editingTitle = root.card.agent
        titleField.text = root.card.label
        titleField.forceActiveFocus()
        titleField.selectAll()
    }
    function endTitleEdit() {
        backend.setDraft("title/" + root.card.agent, "")
        // The field hides; keys go back to the cards (Tab moves on).
        if (titleField.activeFocus) grid.forceActiveFocus()
        if (win.editingTitle === root.card.agent) win.editingTitle = ""
    }
    function cancelTitleEdit() {
        if (!root.editingTitle) return
        root.endTitleEdit()
    }
    function saveTitle() {
        // An empty title is refused (with a notice) and the field stays open.
        if (backend.renameCard(root.card.agent, titleField.text)) root.endTitleEdit()
    }

    Component.onCompleted: Qt.callLater(() => {
        if (typeof win === "undefined") return
        if (root.editingTitle) {
            // Carried over from this card's previous place, unless the user
            // has since moved on to typing somewhere else.
            if (!win.focusLost()) {
                root.endTitleEdit()
            } else {
                titleField.text = backend.draft("title/" + root.card.agent) || root.card.label
                titleField.forceActiveFocus()
                titleField.cursorPosition = titleField.length
                return
            }
        }
        const memo = win.focusMemo
        if (memo && memo.task && memo.agent === root.card.agent && win.focusLost()) {
            taskField.forceActiveFocus()
            taskField.cursorPosition = taskField.length
        }
    })

    function submit() {
        const count = drafted
        if (count === 0) {
            win.toast(qsTr("Pick an option or write a note first"))
            return
        }
        if (backend.submitCard(card.agent))
            win.toast(qsTr("Sent %n answers to %1", "", count).arg(backend.targetFor(root.card.agent)))
    }

    function stateText(state) {
        switch (state) {
        case "needs_you": return qsTr("needs you")
        case "working": return qsTr("working")
        case "waiting": return qsTr("waiting")
        case "done": return qsTr("done")
        case "info": return qsTr("info")
        default: return state || ""
        }
    }

    function liveText(status) {
        switch (status) {
        case "working": return qsTr("working")
        case "blocked": return qsTr("blocked")
        case "done": return qsTr("done")
        case "idle": return qsTr("idle")
        case "gone": return qsTr("gone")
        default: return qsTr("status unknown")
        }
    }

    function when(iso) {
        if (!iso) return ""
        const d = new Date(iso)
        if (isNaN(d.getTime())) return iso
        const today = new Date()
        const sameDay = d.toDateString() === today.toDateString()
        return sameDay ? Qt.formatTime(d, Qt.locale().timeFormat(Locale.ShortFormat))
                       : Qt.formatDateTime(d, Qt.locale().dateTimeFormat(Locale.ShortFormat))
    }

    ColumnLayout {
        id: body
        x: 16
        y: 14
        width: parent.width - 32
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            StatusDot {
                status: root.card.liveStatus
                Layout.alignment: Qt.AlignVCenter
                HoverHandler { id: dotHover }
                ToolTip.visible: dotHover.hovered
                ToolTip.text: root.liveText(root.card.liveStatus)
            }
            // The title: double-click it (or the pencil) to rename the card.
            // Only the label shown changes; the agent's name stays.
            Item {
                id: titleBox
                Layout.fillWidth: true
                implicitHeight: root.editingTitle ? titleField.implicitHeight : titleText.implicitHeight
                HoverHandler { id: titleHover }
                Text {
                    id: titleText
                    visible: !root.editingTitle
                    width: Math.min(implicitWidth, parent.width - (pencil.visible ? pencil.width + 6 : 0))
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.card.label
                    color: theme.brightForeground
                    font.pixelSize: 16
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    TapHandler {
                        acceptedButtons: Qt.LeftButton
                        onDoubleTapped: root.startTitleEdit()
                    }
                    ToolTip.visible: titleHover.hovered && !root.editingTitle && titleText.truncated
                    ToolTip.text: root.card.label
                }
                ChoiceButton {
                    id: pencil
                    visible: !root.editingTitle && !root.card.provisional && !root.isMaster && (titleHover.hovered || activeFocus)
                    anchors.left: titleText.right
                    anchors.leftMargin: 6
                    anchors.verticalCenter: parent.verticalCenter
                    text: "✎"
                    implicitWidth: 24
                    implicitHeight: 22
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Rename this card (double-click the title works too)")
                    onClicked: root.startTitleEdit()
                }
                RowLayout {
                    visible: root.editingTitle
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 4
                    NoteField {
                        id: titleField
                        Layout.fillWidth: true
                        implicitHeight: 30
                        font.pixelSize: 15
                        maximumLength: 80
                        placeholderText: qsTr("Title for %1").arg(root.card.agent)
                        onTextChanged: if (root.editingTitle) backend.setDraft("title/" + root.card.agent, text)
                        // Clicking elsewhere in the window cancels. Switching
                        // to another window, or this card moving to another
                        // row (it is rebuilt there), doesn't.
                        // (Buttons here never take focus, so ↺ doesn't cancel.)
                        onActiveFocusChanged: if (!activeFocus && root.editingTitle && !root.dying && win.active)
                            Qt.callLater(() => {
                                if (typeof root === "undefined" || !root || root.dying || !win.active) return
                                // Rebuilt in another row: the new card carries the edit.
                                if (root.parent === null || root.parent.parent === null) return
                                root.cancelTitleEdit()
                            })
                        Keys.onPressed: event => {
                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                root.saveTitle()
                                event.accepted = true
                            } else if (event.key === Qt.Key_Escape) {
                                // Usually the window's Esc shortcut gets there first
                                // (focus leaves the field, which cancels); kept for safety.
                                root.cancelTitleEdit()
                                event.accepted = true
                            }
                        }
                    }
                    ChoiceButton {
                        visible: backend.labelsRevision >= 0 && backend.customTitle(root.card.agent)
                        text: "↺"
                        implicitWidth: 28
                        implicitHeight: 28
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Reset title to “%1”").arg(root.card.defaultLabel)
                        onClicked: {
                            root.endTitleEdit()
                            backend.resetTitle(root.card.agent)
                        }
                    }
                }
            }
            Text {
                text: root.when(root.card.updatedAt)
                color: theme.muted
                font.pixelSize: 11
            }
            ChoiceButton {
                visible: !root.gone
                text: qsTr("Peek")
                implicitHeight: 24
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Show the last lines of %1's terminal (read-only)").arg(root.card.agent)
                onClicked: win.openPeek(root.card.agent, root.isMaster ? root.card.agent : root.card.label)
            }
            ChoiceButton {
                visible: !root.gone && !root.isMaster
                text: qsTr("New task")
                implicitHeight: 24
                enabled: root.busy === ""
                ToolTip.visible: hovered
                ToolTip.text: qsTr("New task (fresh session): %1 hands off, then starts again without its old conversation").arg(root.card.agent)
                onClicked: win.askFresh(root.card.agent, root.card.label)
            }
            // A running agent is closed; one that isn't is only dismissed.
            ChoiceButton {
                visible: !root.isMaster
                text: "✕"
                implicitWidth: 26
                implicitHeight: 24
                enabled: root.busy === ""
                ToolTip.visible: hovered
                ToolTip.text: root.gone ? qsTr("Dismiss this card (%1 isn't running)").arg(root.card.agent)
                                        : qsTr("Close this session (it can be resumed from the side panel)")
                onClicked: root.gone ? win.askDismiss(root.card.agent, root.card.label)
                                     : win.askClose(root.card.agent, root.card.label, root.card.liveStatus)
            }
        }

        // The agent's role in the team (v0.13), when team.json names it.
        Text {
            readonly property var role: root.card.teamRole || ({})
            Layout.fillWidth: true
            Layout.topMargin: -4
            visible: (role.title || "") !== ""
            text: (role.emoji ? role.emoji + " " : "") + (role.title || "") + (role.dept ? " · " + role.dept : "")
            color: theme.muted
            font.pixelSize: 12
            elide: Text.ElideRight
            HoverHandler { id: roleHover }
            ToolTip.visible: roleHover.hovered && truncated
            ToolTip.text: text
        }

        // Status chips on their own line, so the header fits the card width.
        Flow {
            Layout.fillWidth: true
            spacing: 6
            visible: children.some(c => c.visible)
                Rectangle {
                    visible: root.running || root.blocked
                    implicitWidth: liveChip.implicitWidth + 14
                    implicitHeight: 20
                    radius: Math.min(4, theme.radius)
                    color: Qt.alpha(root.tone, 0.22)
                    border.width: 1
                    border.color: Qt.alpha(root.tone, 0.6)
                    Text {
                        id: liveChip
                        anchors.centerIn: parent
                        text: root.blocked ? qsTr("blocked") : qsTr("running")
                        // The theme's own text colour reads on the tint in light
                        // and dark themes alike.
                        color: theme.brightForeground
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                }
                Rectangle {
                    visible: root.backgroundCount > 0
                    implicitWidth: bgChip.implicitWidth + 14
                    implicitHeight: 20
                    radius: Math.min(4, theme.radius)
                    color: Qt.alpha(theme.yellow, 0.22)
                    border.width: 1
                    border.color: Qt.alpha(theme.yellow, 0.7)
                    Text {
                        id: bgChip
                        anchors.centerIn: parent
                        text: qsTr("%n background tasks", "", root.backgroundCount)
                        color: theme.brightForeground
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                    HoverHandler { id: bgHover }
                    ToolTip.visible: bgHover.hovered
                    ToolTip.text: root.backgroundCount > 0 && backend.sessionsRevision >= 0
                                  ? backend.backgroundTasks(root.card.agent).join("\n") : ""
                }
                Rectangle {
                    visible: root.card.openCount > 0
                    implicitWidth: Math.max(22, badge.implicitWidth + 12)
                    implicitHeight: 22
                    radius: 11
                    color: theme.accent
                    Text {
                        id: badge
                        anchors.centerIn: parent
                        text: root.card.openCount
                        color: theme.accentForeground
                        font.pixelSize: 12
                        font.weight: Font.Bold
                    }
                    HoverHandler { id: badgeHover }
                    ToolTip.visible: badgeHover.hovered
                    ToolTip.text: qsTr("%n open questions", "", root.card.openCount)
                }
                Rectangle {
                    implicitWidth: stateChip.implicitWidth + 12
                    implicitHeight: 20
                    radius: Math.min(4, theme.radius)
                    color: root.needsYou ? Qt.alpha(theme.accent, 0.18) : Qt.alpha(theme.foreground, 0.06)
                    Text {
                        id: stateChip
                        anchors.centerIn: parent
                        text: root.gone ? qsTr("gone") : root.card.provisional ? qsTr("new") : root.stateText(root.card.cardState)
                        color: root.needsYou ? theme.accent : theme.muted
                        font.pixelSize: 11
                        font.weight: Font.Medium
                    }
                }
                // Tokens and an estimated cost from the transcript (v0.9).
                Rectangle {
                    visible: !root.gone && (root.cost.sessionTokens !== undefined || (root.cost.error || "") !== "")
                    implicitWidth: costChip.implicitWidth + 12
                    implicitHeight: 20
                    radius: Math.min(4, theme.radius)
                    color: Qt.alpha(theme.foreground, 0.06)
                    Text {
                        id: costChip
                        anchors.centerIn: parent
                        text: root.cost.sessionTokens === undefined ? qsTr("cost unknown")
                              : qsTr("%1 today · %2 session").arg(root.money(root.cost.todayCost)).arg(root.money(root.cost.sessionCost))
                                + ((root.cost.unknownModels || []).length > 0 ? " +?" : "")
                                + ((root.cost.error || "") !== "" ? " !" : "")
                        color: theme.muted
                        font.pixelSize: 11
                    }
                    HoverHandler { id: costHover }
                    ToolTip.visible: costHover.hovered
                    ToolTip.text: root.cost.sessionTokens === undefined ? qsTr("Its transcript couldn't be read: %1").arg(root.cost.error || "")
                        : qsTr("%1 tokens today, %2 this session.").arg(root.tokens(root.cost.todayTokens)).arg(root.tokens(root.cost.sessionTokens))
                          + "\n" + qsTr("An estimate at Anthropic's API list prices; a subscription bills differently.")
                          + ((root.cost.unknownModels || []).length > 0
                             ? "\n" + qsTr("No price known for %1 (%2 tokens left out).").arg(root.cost.unknownModels.join(", ")).arg(root.tokens(root.cost.unpriced))
                             : "")
                          + ((root.cost.error || "") !== "" ? "\n" + qsTr("Last look failed: %1").arg(root.cost.error) : "")
                }
        }

        // What it's doing right now: Claude's spinner line (v0.9).
        RowLayout {
            Layout.fillWidth: true
            visible: root.running
            spacing: 8
            Text {
                Layout.fillWidth: true
                text: root.activity.text || qsTr("Working…")
                color: root.activity.stale ? theme.muted : theme.green
                font.pixelSize: 12
                elide: Text.ElideRight
            }
            Text {
                text: root.activity.stale ? "" : (root.activity.elapsed || "") !== "" ? root.activity.elapsed
                      : root.activity.since !== undefined ? root.since(root.activity.since) : ""
                color: theme.muted
                font.pixelSize: 12
                font.family: "monospace"
            }
        }

        PermissionPrompt {
            Layout.fillWidth: true
            agent: root.card.agent
            // Never keys pressed in master's own terminal from its questions.
            active: root.blocked && !root.isMaster
        }

        Text {
            Layout.fillWidth: true
            visible: text !== ""
            text: root.card.topic || ""
            color: theme.muted
            font.pixelSize: 12
            elide: Text.ElideRight
        }

        Text {
            Layout.fillWidth: true
            visible: text !== ""
            text: root.card.headlineRich || ""
            textFormat: Text.StyledText
            linkColor: theme.accent
            onLinkActivated: link => backend.openHref(link)
            HoverHandler { cursorShape: parent.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor }
            color: theme.brightForeground
            font.pixelSize: 15
            font.weight: Font.Medium
            wrapMode: Text.Wrap
        }

        // A close that didn't go through (section 8).
        RowLayout {
            Layout.fillWidth: true
            visible: root.closeError !== ""
            spacing: 8
            Text {
                Layout.fillWidth: true
                text: root.closeError
                color: theme.red
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Text {
                text: qsTr("Dismiss")
                color: theme.muted
                font.pixelSize: 12
                font.underline: true
                HoverHandler { cursorShape: Qt.PointingHandCursor }
                TapHandler { onTapped: backend.dismissCloseError(root.card.agent) }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: text !== ""
            // Markdown links ignore linkColor, so the briefing comes as rich
            // text with the links already coloured.
            text: root.card.briefing ? backend.briefingHtml(root.card.briefing, theme.accent) : ""
            textFormat: Text.RichText
            color: theme.foreground
            font.pixelSize: 13
            lineHeight: 1.15
            wrapMode: Text.Wrap
            onLinkActivated: link => backend.openHref(link)
            HoverHandler { cursorShape: parent.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor }
        }

        // Links: files, folders, URLs and commands the report mentions.
        Flow {
            Layout.fillWidth: true
            spacing: 6
            visible: (root.card.links || []).length > 0
            Repeater {
                model: root.card.links || []
                delegate: LinkChip {
                    required property var modelData
                    link: modelData
                }
            }
        }

        Repeater {
            model: root.card.questions
            delegate: QuestionBlock {
                required property var modelData
                required property int index
                cardIndex: root.card.orderIndex
                questionIndex: index
                Layout.fillWidth: true
                onSubmitRequested: root.submit()
                Layout.topMargin: 2
                agent: root.card.agent
                question: modelData
            }
        }

        // One Submit per card: every drafted answer goes out as one batch.
        RowLayout {
            Layout.fillWidth: true
            visible: (root.card.questions || []).length > 0
            spacing: 10
            ChoiceButton {
                text: root.drafted > 0 ? qsTr("Submit %n answers", "", root.drafted) : qsTr("Submit")
                hint: "Ctrl+↵"
                primary: true
                enabled: root.drafted > 0
                implicitHeight: 34
                onClicked: root.submit()
            }
            Text {
                Layout.fillWidth: true
                text: root.drafted > 0 && root.drafted < root.card.openCount
                      ? qsTr("Unanswered questions stay open for master")
                      : ""
                color: theme.muted
                font.pixelSize: 12
                elide: Text.ElideRight
            }
        }

        // A new task for this agent, beyond what its questions offer. It goes
        // to master as a general message naming the agent.
        RowLayout {
            visible: !root.isMaster
            Layout.fillWidth: true
            Layout.topMargin: 2
            spacing: 6
            readonly property string key: "task/" + root.card.agent
            readonly property int imageCount: backend.draftRevision >= 0 ? backend.images(key).length : 0
            NoteField {
                id: taskField
                Layout.fillWidth: true
                placeholderText: qsTr("New task for %1").arg(root.card.label || root.card.agent)
                text: backend.draft(parent.key)
                onTextChanged: backend.setDraft(parent.key, text)
                onActiveFocusChanged: if (activeFocus) win.focusMemo = {agent: root.card.agent, task: true}
                Keys.onPressed: event => {
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        root.sendTask()
                        event.accepted = true
                    } else if (event.key === Qt.Key_Escape) {
                        grid.forceActiveFocus()
                        event.accepted = true
                    } else if (event.matches(StandardKey.Paste) && backend.pasteImage(parent.key)) {
                        event.accepted = true
                    }
                }
                Connections {
                    target: backend
                    function onDraftsChanged() {
                        const saved = backend.draft("task/" + root.card.agent)
                        if (saved !== taskField.text) taskField.text = saved
                    }
                }
            }
            ChoiceButton {
                visible: parent.imageCount > 0
                text: qsTr("%n images", "", parent.imageCount) + "  ✕"
                implicitHeight: 34
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Remove the images")
                onClicked: backend.images(parent.key).forEach(p => backend.removeImage(parent.key, p))
            }
            ChoiceButton {
                text: qsTr("Send")
                hint: "↵"
                primary: taskField.text.trim() !== "" || parent.imageCount > 0
                enabled: primary
                implicitHeight: 34
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Sends “task for %1: …” to master").arg(root.card.agent)
                onClicked: root.sendTask()
            }
        }

        Flow {
            id: actionFlow
            Layout.fillWidth: true
            Layout.topMargin: 2
            spacing: 6
            visible: (root.card.actions || []).length > 0
            Repeater {
                model: root.card.actions
                delegate: ChoiceButton {
                    required property var modelData
                    text: modelData.label || modelData.id
                    maxWidth: actionFlow.width
                    implicitHeight: Math.max(28, labelHeight + 12)
                    ToolTip.visible: hovered
                    ToolTip.text: (cut ? text + "\n" : "") + (modelData.id === "open" ? qsTr("herdr agent focus %1").arg(root.card.agent)
                                                         : qsTr("Sends “%1” to master").arg(modelData.message || modelData.id))
                    onClicked: backend.runAction(root.card.agent, modelData.id)
                }
            }
        }

        // Earlier headlines, collapsed by default.
        ColumnLayout {
            Layout.fillWidth: true
            visible: (root.card.history || []).length > 0
            spacing: 4
            Text {
                text: (root.historyOpen ? qsTr("Hide history (%1)") : qsTr("Show history (%1)")).arg((root.card.history || []).length)
                color: theme.muted
                font.pixelSize: 12
                TapHandler { onTapped: root.historyOpen = !root.historyOpen }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
            }
            Repeater {
                model: root.historyOpen ? root.card.history : []
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        text: root.when(modelData.at)
                        color: theme.muted
                        font.pixelSize: 12
                        Layout.alignment: Qt.AlignTop
                    }
                    Text {
                        Layout.fillWidth: true
                        text: modelData.headline || ""
                        color: theme.foreground
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }

    // While its session is being closed.
    Rectangle {
        anchors.fill: parent
        visible: root.busy !== ""
        radius: root.radius
        color: Qt.alpha(theme.background, 0.75)
        Text {
            anchors.centerIn: parent
            text: qsTr("Closing %1…").arg(root.card.label)
            color: theme.brightForeground
            font.pixelSize: 15
            font.weight: Font.DemiBold
        }
        // Swallow clicks while it closes.
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; hoverEnabled: true }
    }
}
