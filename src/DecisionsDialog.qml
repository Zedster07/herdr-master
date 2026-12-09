import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Decisions (v0.18): everything waiting on the user, most pressing first:
// open card questions, proposed Tech requests, Scout deadlines within 14
// days (PROTOCOL.md section 25). A card question is answered here as its
// card's Submit would send it (the picks and note are the card's own draft);
// Tech and Scout open their view on that item. Snoozing only quiets the
// reminders; the decision stays listed, last.
Popup {
    id: root
    readonly property var decisions: backend.decisions
    readonly property var items: decisions.items
    // The rows are drawn from the keys, which change only when a decision
    // comes, goes or moves; a row's content updates in place, so a pick, a
    // caret or an open menu isn't lost when another row (or an agent's
    // idle state) changes.
    property var topKeys: []
    property var laterKeys: []
    readonly property var byKey: {
        const m = {}
        for (const d of items) m[d.key] = d
        return m
    }
    function syncKeys() {
        const t = items.filter(d => d.top).map(d => d.key)
        const l = items.filter(d => !d.top).map(d => d.key)
        if (t.join("\n") !== topKeys.join("\n")) topKeys = t
        if (l.join("\n") !== laterKeys.join("\n")) laterKeys = l
        // What you're answering moved out of the top 5 (a group's blocker was
        // answered, or something more pressing came): open Later, so it stays in view.
        const typed = typingKey === "" ? null
            : items.find(d => !d.top && (d.key === typingKey || (d.questions || []).some(q => q.key === typingKey)))
        if (typed) {
            laterOpen = true
            if (laterAgent !== "" && typed.agent !== laterAgent) laterAgent = ""
        }
        syncShown()
    }
    // "Later (N)" stays folded until opened; a group shows its questions once opened.
    property bool laterOpen: false
    // "+N more from <agent>": Later shows that agent's other decisions only.
    property string laterAgent: ""
    // Kept as keys and only replaced when they change, so its rows aren't rebuilt.
    property var laterShown: []
    function syncShown() {
        // The filter ends once its agent has nothing left in Later.
        if (laterAgent !== "" && !laterKeys.some(k => (byKey[k] || {}).agent === laterAgent))
            laterAgent = ""
        const k = laterAgent === "" ? laterKeys : laterKeys.filter(k => (byKey[k] || {}).agent === laterAgent)
        if (k.join("\n") !== laterShown.join("\n")) laterShown = k
    }
    onLaterAgentChanged: syncShown()
    function toggleLater() {
        // Filtered: the header shows them all again; else it opens or folds Later.
        if (laterOpen && laterAgent !== "") { laterAgent = ""; return }
        laterOpen = !laterOpen
    }
    function showAgent(agent) {
        laterAgent = agent
        laterOpen = true
        laterHeader.forceActiveFocus()  // where the view goes; Space shows all again
        scrollToLater.restart()
    }
    // After the agent's decisions are laid out below Later's header.
    Timer {
        id: scrollToLater
        interval: 60
        onTriggered: flick.contentY = Math.max(0, Math.min(laterHeader.y, flick.contentHeight - flick.height))
    }
    property var openGroups: ({})
    function toggleGroup(key) {
        const g = Object.assign({}, openGroups)
        g[key] = !g[key]
        openGroups = g
    }
    onItemsChanged: syncKeys()
    Component.onCompleted: syncKeys()
    anchors.centerIn: parent
    width: Math.min(1000, win.width - 40)
    height: win.height - 40
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    padding: 18
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.surface
        radius: Math.min(10, theme.radius)
        border.color: Qt.alpha(theme.foreground, 0.15)
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }

    // Ages are shown from askedAt against this clock (ticks every 30 s).
    property real now: Date.now()
    Timer { interval: 30000; running: root.opened; repeat: true; onTriggered: root.now = Date.now() }
    onOpened: { now = Date.now(); flick.contentY = 0; typingKey = ""; laterAgent = "" }
    onClosed: { typingKey = ""; snoozeMenu.close() }
    // Esc: an open snooze menu first, then the inbox.
    function closeInner() {
        if (!snoozeMenu.opened) return false
        snoozeMenu.close()
        return true
    }
    // One menu for every row (a row can be redrawn while it's open).
    property string snoozeKey: ""
    Menu {
        id: snoozeMenu
        MenuItem { text: qsTr("For 1 hour"); onTriggered: root.decisions.snooze(root.snoozeKey, "hour") }
        MenuItem { text: qsTr("For today"); onTriggered: root.decisions.snooze(root.snoozeKey, "today") }
        MenuItem { text: qsTr("Until it changes"); onTriggered: root.decisions.snooze(root.snoozeKey, "change") }
    }
    // The hours typed: saved when the box is left; a time that isn't one
    // puts the saved hours back and says so.
    function commitHours(field) {
        if (field.text === (field === fromField ? decisions.activeFrom : decisions.activeTo)) return
        if (!field.acceptableInput) {
            fromField.text = decisions.activeFrom
            toField.text = decisions.activeTo
            win.toast(qsTr("Hours are written as HH:MM, like 09:00."))
            return
        }
        decisions.setActiveHours(fromField.text, toField.text)
    }
    // The note box being typed in: a redraw (the list changed) gives it back
    // its focus and cursor.
    property string typingKey: ""
    property int typingCursor: 0
    property real typingLostAt: 0

    function ageText(askedAt) {
        if (!askedAt) return qsTr("time unknown")
        const s = Math.max(0, (root.now - Date.parse(askedAt)) / 1000)
        if (s < 90) return qsTr("just now")
        const m = Math.floor(s / 60)
        if (m < 60) return qsTr("%1 min ago").arg(m)
        const h = Math.floor(m / 60)
        if (h < 48) return h === 1 ? qsTr("1 hour ago") : qsTr("%1 hours ago").arg(h)
        return qsTr("%1 days ago").arg(Math.floor(h / 24))
    }
    function priorityText(p) {
        return p === "blocker" ? qsTr("Blocker") : p === "high" ? qsTr("High") : p === "low" ? qsTr("Low") : ""
    }
    function priorityColor(p) {
        return p === "blocker" ? theme.red : p === "high" ? theme.yellow : theme.muted
    }
    function snoozeText(s) {
        if (!s || !s.mode) return ""
        if (s.mode === "change") return qsTr("snoozed until it changes")
        const t = new Date(Date.parse(s.until))
        return qsTr("snoozed until %1").arg(t.toLocaleTimeString(Qt.locale(), "HH:mm"))
    }
    function reminderText() {
        const d = decisions, st = d.reminderState
        if (!d.remindersOn) return qsTr("Reminders are off.")
        if (st.missing) return qsTr("The reminder timer hasn't run yet: install it with bin/install-reminders (then it runs every minute, even with this window closed).")
        if (st.stale) return qsTr("The reminder timer hasn't run since %1: is herdr-reminders.timer on? (systemctl --user status herdr-reminders.timer)").arg(st.lastRun || "?")
                             + (st.error ? " " + qsTr("Its last run said: %1").arg(st.error) : "")
        if (st.error && st.error !== "") return qsTr("Reminder problem: %1").arg(st.error)
        let t = qsTr("Last checked %1.").arg(st.lastRun)
        if (st.herdrOk === false) t += " " + qsTr("herdr couldn't be read, so stalls can't be told.")
        else if (st.stalled) t += " " + qsTr("No agent is working.")
        const n = st.lastNotice || {}
        if (n.time) t += " " + qsTr("Last reminder %1: %2").arg(n.time).arg(n.title)
        return t
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Text {
                text: qsTr("Top decisions")
                color: theme.brightForeground
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Text {
                Layout.fillWidth: true
                text: (root.decisions.count === 1 ? qsTr("1 waiting for you") : qsTr("%1 waiting for you").arg(root.decisions.count))
                      + (root.decisions.blockerCount > 0
                         ? " · " + (root.decisions.blockerCount === 1 ? qsTr("1 blocker") : qsTr("%1 blockers").arg(root.decisions.blockerCount))
                         : "")
                      + (root.decisions.laterCount > 0 ? " · " + qsTr("and %1 later").arg(root.decisions.laterCount) : "")
                color: theme.muted
                font.pixelSize: 13
                elide: Text.ElideRight
            }
            Button {
                text: qsTr("Close")
                flat: true
                font.capitalization: Font.MixedCase
                implicitHeight: 36
                onClicked: root.close()
            }
        }

        // Reminders: on/off, how often, the hours; and what the timer last did.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: remCol.implicitHeight + 20
            radius: Math.min(8, theme.radius)
            color: theme.surfaceDark
            ColumnLayout {
                id: remCol
                anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
                spacing: 8
                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    Switch {
                        id: remSwitch
                        text: qsTr("Remind me when work stalls on a decision")
                        checked: root.decisions.remindersOn
                        onToggled: root.decisions.setRemindersOn(checked)
                        font.pixelSize: 13
                        implicitHeight: 36
                    }
                    Text {
                        height: 36
                        verticalAlignment: Text.AlignVCenter
                        text: qsTr("every")
                        color: theme.foreground
                        font.pixelSize: 13
                        opacity: root.decisions.remindersOn ? 1 : 0.5
                    }
                    Repeater {
                        model: [30, 60, 120, 240]
                        delegate: ChoiceButton {
                            required property int modelData
                            anchors.verticalCenter: undefined
                            y: 2
                            text: modelData < 60 ? qsTr("%1 min").arg(modelData) : modelData === 60 ? qsTr("1 h") : qsTr("%1 h").arg(modelData / 60)
                            selected: root.decisions.intervalMinutes === modelData
                            enabled: root.decisions.remindersOn
                            Accessible.name: qsTr("Remind every %1").arg(text)
                            onClicked: root.decisions.setIntervalMinutes(modelData)
                        }
                    }
                    Text {
                        height: 36
                        verticalAlignment: Text.AlignVCenter
                        text: qsTr("between")
                        color: theme.foreground
                        font.pixelSize: 13
                        opacity: root.decisions.remindersOn ? 1 : 0.5
                    }
                    NoteField {
                        id: fromField
                        width: 64
                        enabled: root.decisions.remindersOn
                        text: root.decisions.activeFrom
                        inputMask: "99:99"
                        Accessible.name: qsTr("Reminders from (HH:MM)")
                        onEditingFinished: root.commitHours(fromField)
                        onActiveFocusChanged: if (!activeFocus) root.commitHours(fromField)
                    }
                    Text {
                        height: 34
                        verticalAlignment: Text.AlignVCenter
                        text: qsTr("and")
                        color: theme.foreground
                        font.pixelSize: 13
                        opacity: root.decisions.remindersOn ? 1 : 0.5
                    }
                    NoteField {
                        id: toField
                        width: 64
                        enabled: root.decisions.remindersOn
                        text: root.decisions.activeTo
                        inputMask: "99:99"
                        Accessible.name: qsTr("Reminders until (HH:MM)")
                        onEditingFinished: root.commitHours(toField)
                        onActiveFocusChanged: if (!activeFocus) root.commitHours(toField)
                    }
                    // A bad time typed: the saved hours come back into the boxes.
                    Connections {
                        target: root.decisions
                        function onSettingsChanged() {
                            // Not under the user's typing (another setting was saved meanwhile).
                            if (!fromField.activeFocus) fromField.text = root.decisions.activeFrom
                            if (!toField.activeFocus) toField.text = root.decisions.activeTo
                        }
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("A desktop notice names the top decisions when no agent is working and one has waited 30 minutes, and again at that interval while it lasts; a new blocker is told at once. Nothing leaves this computer.")
                    color: theme.muted
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
                Text {
                    Layout.fillWidth: true
                    text: root.decisions.settingsError !== "" ? root.decisions.settingsError : root.reminderText()
                    textFormat: Text.PlainText
                    color: root.decisions.settingsError !== "" || root.decisions.reminderState.stale
                           || root.decisions.reminderState.missing || (root.decisions.reminderState.error || "") !== ""
                           ? theme.yellow : theme.foreground
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
            }
        }

        // Fields read as defaults (a bad priority or time on a card).
        Text {
            Layout.fillWidth: true
            visible: root.decisions.problems.length > 0
            text: root.decisions.problems.join("\n")
            textFormat: Text.PlainText
            color: theme.yellow
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }

        Text {
            Layout.fillWidth: true
            visible: root.decisions.count === 0
            text: root.items.length === 0
                  ? qsTr("Nothing waits on you. Questions on cards, proposed Tech requests and Scout deadlines within 14 days show here.")
                  : qsTr("Nothing pressing: what's left is low or snoozed, under Later.")
            color: theme.muted
            font.pixelSize: 14
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            topPadding: 30
        }

        Flickable {
            id: flick
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: width
            contentHeight: list.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            Column {
                id: list
                width: flick.width - 12
                spacing: 10
                Repeater {
                    model: root.topKeys
                    delegate: DecisionRow {}
                }
                // Everything else, folded: the rest of the open ones, the low ones, the snoozed ones.
                Rectangle {
                    id: laterHeader
                    visible: root.laterKeys.length > 0
                    width: list.width
                    height: 38
                    radius: Math.min(8, theme.radius)
                    color: laterArea.containsMouse ? Qt.alpha(theme.foreground, 0.06) : "transparent"
                    border.width: activeFocus ? 2 : 1
                    border.color: activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.12)
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: 12
                        text: (root.laterOpen ? "▾ " : "▸ ") + (root.laterOpen && root.laterAgent !== ""
                              ? qsTr("Later: %1 from %2 of %3").arg(root.laterShown.length).arg(root.laterAgent).arg(root.laterKeys.length)
                              : qsTr("Later (%1)").arg(root.laterKeys.length))
                        color: theme.foreground
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: parent.right
                        anchors.rightMargin: 12
                        // A blocker beyond the top 5 is said here (it's told once it's in the top).
                        readonly property int blockers: (root.laterOpen ? root.laterShown : root.laterKeys)
                                                        .filter(k => (root.byKey[k] || {}).priority === "blocker").length
                        text: (blockers > 0 ? (blockers === 1 ? qsTr("1 blocker waits here") : qsTr("%1 blockers wait here").arg(blockers)) + " · " : "")
                              + qsTr("less pressing, low and snoozed; not counted or reminded")
                        color: blockers > 0 ? theme.red : theme.muted
                        font.pixelSize: 12
                    }
                    MouseArea {
                        id: laterArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.toggleLater()
                    }
                    // Reachable with Tab; Space or Enter opens it, as a button.
                    activeFocusOnTab: true
                    Keys.onPressed: (event) => {
                        if (event.key === Qt.Key_Space || event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                            root.toggleLater()
                            event.accepted = true
                        }
                    }
                    Accessible.onPressAction: root.toggleLater()
                    Accessible.role: Accessible.Button
                    Accessible.name: root.laterOpen ? qsTr("Hide the later decisions") : qsTr("Show the %1 later decisions").arg(root.laterKeys.length)
                }
                Repeater {
                    model: root.laterOpen ? root.laterShown : []
                    delegate: DecisionRow {}
                }
                ChoiceButton {
                    visible: root.laterOpen && root.laterAgent !== "" && root.laterKeys.length > 0
                    text: qsTr("Show all %1 later").arg(root.laterKeys.length)
                    onClicked: root.laterAgent = ""
                }
            }
        }
    }

    // One question's options, note and Send: the card's own draft, sent alone.
    component QuestionPart: ColumnLayout {
        id: part
        required property var q          // a question item (questionId, questionKind, options, ...)
        property bool showText: false    // a group's questions show their own text
        readonly property string agent: q.agent || ""
        readonly property string draftKey: agent + "/" + (q.questionId || "")
        readonly property string typingId: q.key || ""
        // Only picks the question still offers count (answerOne would refuse the rest).
        readonly property var picked: backend.draftRevision >= 0
                                      ? backend.draft(draftKey + "#sel").split(",")
                                               .filter(s => s !== "" && (q.options || []).some(o => o.id === s)) : []
        readonly property string note: backend.draftRevision >= 0 ? backend.draft(draftKey) : ""
        // Images pasted on the card go with the answer: shown here, and counted.
        readonly property var images: backend.draftRevision >= 0 ? backend.images(draftKey + "#img") : []
        readonly property bool hasNote: q.questionKind === "text" || q.allowText === true
        readonly property bool drafted: picked.length > 0 || note.trim() !== "" || images.length > 0
        spacing: 6

        function pick(id) {
            let sel = picked.slice()
            if (q.questionKind === "multi")
                sel = sel.indexOf(id) >= 0 ? sel.filter(x => x !== id) : sel.concat([id])
            else
                sel = sel[0] === id ? [] : [id]
            backend.setDraft(draftKey + "#sel", sel.join(","))
        }

        Text {
            Layout.fillWidth: true
            visible: part.showText
            text: (q.priority === "blocker" ? "⛔ " : q.priority === "high" ? "❗ " : "") + (q.text || "")
            textFormat: Text.PlainText
            color: theme.brightForeground
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: part.showText && (q.recommended || "") !== ""
            text: qsTr("Recommended: %1").arg(q.recommended || "")
            textFormat: Text.PlainText
            color: theme.accent
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        Flow {
            Layout.fillWidth: true
            visible: q.questionKind !== "text" && (q.options || []).length > 0
            spacing: 6
            Repeater {
                model: q.options || []
                delegate: ChoiceButton {
                    required property var modelData
                    text: modelData.label
                    maxWidth: list.width - 60
                    recommended: modelData.recommended === true
                    mark: modelData.recommended === true ? "★" : ""
                    selected: part.picked.indexOf(modelData.id) >= 0
                    Accessible.name: (selected ? qsTr("%1, picked").arg(modelData.label) : qsTr("Pick %1").arg(modelData.label))
                                     + (modelData.recommended === true ? ", " + qsTr("recommended") : "")
                    onClicked: part.pick(modelData.id)
                }
            }
        }
        NoteField {
            Layout.fillWidth: true
            visible: part.hasNote
            placeholderText: q.questionKind === "text" ? qsTr("Your answer") : qsTr("A note (optional)")
            text: part.note
            onTextEdited: { backend.setDraft(part.draftKey, text); root.typingCursor = cursorPosition }
            onActiveFocusChanged: {
                if (activeFocus) { root.typingKey = part.typingId; root.typingCursor = cursorPosition }
                else root.typingLostAt = Date.now()
            }
            onCursorPositionChanged: if (activeFocus) root.typingCursor = cursorPosition
            // Made anew by a redraw (a row moved) while being typed in: the focus comes back.
            Component.onCompleted: if (root.opened && root.typingKey === part.typingId && Date.now() - root.typingLostAt < 500) {
                forceActiveFocus()
                cursorPosition = Math.min(root.typingCursor, length)
            }
            // As on the card: Enter leaves the box, Ctrl+Enter sends.
            Keys.onPressed: event => {
                if (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter) return
                event.accepted = true
                if (event.modifiers & Qt.ControlModifier) {
                    if (part.drafted) backend.answerOne(part.agent, q.questionId)
                } else {
                    sendButton.forceActiveFocus()
                }
            }
        }
        Text {
            Layout.fillWidth: true
            visible: part.images.length > 0
            text: part.images.length === 1 ? qsTr("1 image attached on the card goes with it.")
                                           : qsTr("%1 images attached on the card go with it.").arg(part.images.length)
            color: theme.muted
            font.pixelSize: 12
        }
        RowLayout {
            spacing: 8
            ChoiceButton {
                id: sendButton
                primary: true
                enabled: part.drafted
                text: qsTr("Send answer")
                Accessible.name: qsTr("Send this answer to %1").arg(backend.target)
                onClicked: backend.answerOne(part.agent, q.questionId)
            }
        }
    }

    component DecisionRow: Rectangle {
        id: row
        required property var modelData
        required property int index
        readonly property var d: root.byKey[modelData] || ({ key: modelData, kind: "", agent: "", label: "", text: "", options: [], idleAgents: [], questions: [] })
        readonly property bool isQuestion: d.kind === "question"
        readonly property bool isGroup: d.kind === "group"
        readonly property bool asleep: !!(d.snoozed && d.snoozed.mode)
        readonly property bool groupOpen: isGroup && root.openGroups[d.key] === true
        // The group's questions by key; the Repeater below only follows the keys,
        // so its questions are kept (focus, picks) while the list changes around them.
        readonly property var memberByKey: {
            const m = {}
            for (const q of (d.questions || [])) m[q.key] = q
            return m
        }
        property var memberKeys: []
        function syncMembers() {
            const k = (d.questions || []).map(q => q.key)
            if (k.join("\n") !== memberKeys.join("\n")) memberKeys = k
        }
        onDChanged: syncMembers()
        Component.onCompleted: syncMembers()
        width: list.width
        height: body.implicitHeight + 24
        radius: Math.min(8, theme.radius)
        color: theme.surfaceDark
        opacity: asleep || d.priority === "low" ? 0.7 : 1
        border.width: 1
        border.color: d.priority === "blocker" ? Qt.alpha(theme.red, 0.6)
                    : d.priority === "high" ? Qt.alpha(theme.yellow, 0.45) : Qt.alpha(theme.foreground, 0.12)

        ColumnLayout {
            id: body
            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 12 }
            spacing: 6

            // Who, how pressing, since when, who idles.
            Flow {
                Layout.fillWidth: true
                spacing: 8
                Rectangle {
                    visible: root.priorityText(row.d.priority) !== ""
                    width: prioText.implicitWidth + 14
                    height: 20
                    radius: 10
                    color: Qt.alpha(root.priorityColor(row.d.priority), 0.2)
                    Text {
                        id: prioText
                        anchors.centerIn: parent
                        text: root.priorityText(row.d.priority)
                        color: root.priorityColor(row.d.priority)
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }
                }
                Text {
                    text: (row.d.emoji ? row.d.emoji + " " : "") + row.d.label
                          + (row.d.kind === "tech" ? " · " + qsTr("Tech %1").arg(row.d.id)
                             : row.d.kind === "scout" ? " · " + qsTr("Scout %1").arg(row.d.id) : "")
                    textFormat: Text.PlainText
                    color: theme.brightForeground
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                }
                Text {
                    text: row.d.kind === "scout"
                          ? (row.d.daysLeft === 0 ? qsTr("deadline today") : row.d.daysLeft === 1 ? qsTr("deadline tomorrow")
                                                     : qsTr("deadline in %1 days").arg(row.d.daysLeft)) + " (" + row.d.deadline + ")"
                          : qsTr("asked %1").arg(root.ageText(row.d.askedAt))
                    color: row.d.kind === "scout" && row.d.daysLeft < 7 ? theme.red : theme.muted
                    font.pixelSize: 12
                    topPadding: 1
                }
                Text {
                    visible: row.d.idle > 0
                    text: (row.d.idle === 1 ? qsTr("1 agent idle:") : qsTr("%1 agents idle:").arg(row.d.idle))
                          + " " + (row.d.idleAgents || []).join(", ")
                    textFormat: Text.PlainText
                    color: theme.yellow
                    font.pixelSize: 12
                    topPadding: 1
                }
                Text {
                    visible: row.asleep
                    text: root.snoozeText(row.d.snoozed)
                    color: theme.muted
                    font.pixelSize: 12
                    font.italic: true
                    topPadding: 1
                }
            }
            Text {
                Layout.fillWidth: true
                text: (row.d.text || "") + (!row.isGroup ? "" : (row.d.questions || []).length === 1 ? "  " + qsTr("(1 question)")
                                                                  : "  " + qsTr("(%1 questions)").arg((row.d.questions || []).length))
                textFormat: Text.PlainText
                color: theme.foreground
                font.pixelSize: 14
                font.weight: row.isGroup ? Font.DemiBold : Font.Normal
                wrapMode: Text.Wrap
            }
            Text {
                Layout.fillWidth: true
                visible: row.d.kind === "tech" && (row.d.technology || "") !== ""
                text: (row.d.current ? row.d.current + " → " : "") + (row.d.technology || "")
                textFormat: Text.PlainText
                color: theme.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Text {
                Layout.fillWidth: true
                visible: (row.d.blocks || "") !== ""
                text: qsTr("Blocks: %1").arg(row.d.blocks || "")
                textFormat: Text.PlainText
                color: theme.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Text {
                Layout.fillWidth: true
                visible: (row.d.recommended || "") !== ""
                text: qsTr("Recommended: %1").arg(row.d.recommended || "")
                textFormat: Text.PlainText
                color: theme.accent
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }

            // A single question: its options, note and Send.
            Loader {
                Layout.fillWidth: true
                active: row.isQuestion
                visible: active
                sourceComponent: QuestionPart { q: row.d }
            }
            // A group: its questions, each with its own answer, once opened.
            Repeater {
                model: row.groupOpen ? row.memberKeys : []
                delegate: Rectangle {
                    required property var modelData
                    Layout.fillWidth: true
                    implicitHeight: qp.implicitHeight + 16
                    color: "transparent"
                    radius: Math.min(6, theme.radius)
                    border.width: 1
                    border.color: Qt.alpha(theme.foreground, 0.08)
                    QuestionPart {
                        id: qp
                        q: row.memberByKey[modelData] || ({ key: modelData, options: [] })
                        showText: true
                        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 8 }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                ChoiceButton {
                    visible: row.isGroup
                    primary: !row.groupOpen
                    text: row.groupOpen ? qsTr("Hide") : (row.d.questions || []).length === 1 ? qsTr("Answer the question ▾")
                                                                     : qsTr("Answer the %1 questions ▾").arg((row.d.questions || []).length)
                    onClicked: root.toggleGroup(row.d.key)
                }
                ChoiceButton {
                    // One per agent in the top: the rest of this agent's, in Later.
                    visible: !!row.d.top && (row.d.more || 0) > 0
                    readonly property int blockers: root.laterKeys.filter(k => (root.byKey[k] || {}).agent === row.d.agent
                                                                       && (root.byKey[k] || {}).priority === "blocker").length
                    text: qsTr("+%1 more from %2").arg(row.d.more || 0).arg(row.d.agent || "")
                          + (blockers > 0 ? " · " + (blockers === 1 ? qsTr("1 blocker") : qsTr("%1 blockers").arg(blockers)) : "")
                    onClicked: root.showAgent(row.d.agent)
                }
                ChoiceButton {
                    visible: row.isQuestion || row.isGroup
                    text: qsTr("On the card ↗")
                    onClicked: {
                        root.close()
                        if (!win.revealCard(row.d.agent))
                            win.toast(qsTr("%1's card isn't on the board.").arg(row.d.label))
                    }
                }
                ChoiceButton {
                    visible: row.d.kind === "tech"
                    primary: true
                    text: qsTr("Decide in Tech →")
                    onClicked: { root.close(); techDialog.showRequest(row.d.id) }
                }
                ChoiceButton {
                    visible: row.d.kind === "scout"
                    primary: true
                    text: qsTr("Triage in Scout →")
                    onClicked: { root.close(); scoutDialog.showOpportunity(row.d.id) }
                }
                Item { Layout.fillWidth: true }
                ChoiceButton {
                    visible: row.asleep
                    text: qsTr("Wake")
                    Accessible.name: qsTr("Remind me about this again")
                    onClicked: root.decisions.unsnooze(row.d.key)
                }
                ChoiceButton {
                    id: snoozeButton
                    visible: !row.asleep && row.d.priority !== "low"
                    text: qsTr("Snooze ▾")
                    Accessible.name: qsTr("Snooze the reminders for this decision")
                    onClicked: {
                        root.snoozeKey = row.d.key
                        snoozeMenu.popup(snoozeButton, 0, snoozeButton.height)
                    }
                }
            }
        }
    }
}
