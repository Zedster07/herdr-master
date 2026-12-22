import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One open question from master, rendered by kind. Picks, the note and its
// images are a draft that the card's Submit sends with the card's other
// answers (PROTOCOL.md 5.1). Tab lands on the block; 1-9 picks (or toggles)
// the option with that number; N opens the note; Ctrl+Enter submits the card.
// Keyboard triage (v0.8): J/K or ↑/↓ go to the next open question, ←/→ move
// over the options and Space picks (or toggles) that one, T types a note,
// Enter submits the card.
// Once sent it shows what went out and whether master has it yet, until
// master rewrites the card without the question.
FocusScope {
    id: block
    property string agent
    property var question: ({})
    // Position for Tab order: card order on screen, then question order.
    property int cardIndex: 0
    property int questionIndex: 0

    signal submitRequested()
    readonly property bool moveOpenTarget: true  // what J/K move from

    readonly property string qid: question.id || ""
    readonly property string kind: question.kind || "single"
    readonly property var options: question.options || []
    readonly property bool hasNote: kind === "text" || question.allow_text === true
    readonly property string key: agent + "/" + qid
    readonly property string answerState: backend.revision >= 0 ? backend.questionState(agent, qid) : ""
    readonly property bool answered: answerState !== ""
    readonly property var selected: backend.draftRevision >= 0
                                    ? backend.draft(key + "#sel").split(",").filter(s => s !== "") : []
    readonly property bool drafted: backend.draftRevision >= 0
                                    && (selected.length > 0 || backend.draft(key).trim() !== ""
                                        || backend.images(key).length > 0)

    // The option ←/→ are on (-1: none yet; a multi starts on the first).
    property int cursor: -1

    activeFocusOnTab: true
    implicitHeight: frame.implicitHeight
    Material.roundedScale: theme.radius

    Component.onCompleted: {
        focusOrder.add(block)
        Qt.callLater(block.restoreFocus)
    }
    // A card that changes rows is made anew in its new row: if this question
    // (or its note) had the focus, take it back, unless the user has moved on.
    onActiveFocusChanged: {
        if (activeFocus && !note.activeFocus) win.focusMemo = {agent: agent, qid: qid, note: false}
        // Kept while the window is in the background (alt-tab and back).
        if (!activeFocus && win.active) cursor = -1
        else if (activeFocus && cursor < 0 && !answered && options.length > 0) cursor = 0
    }
    // Master rewrote the question with fewer options.
    onOptionsChanged: if (cursor >= options.length) cursor = options.length - 1
    Component.onDestruction: {
        focusOrder.remove(block)
        // The focused question went away: ↓/↑ go on from the grid.
        if (activeFocus) Qt.callLater(() => { if (typeof win !== "undefined" && win.focusLost()) grid.forceActiveFocus() })
    }
    function restoreFocus() {
        // A copy dropped right after it was made (its card changed rows at
        // once) has lost its context by now.
        if (typeof win === "undefined") return
        const memo = win.focusMemo
        if (!memo || memo.agent !== agent || memo.qid !== qid || !visible) return
        if (!win.focusLost()) return
        if (memo.note && hasNote && !answered) {
            note.forceActiveFocus()
            note.cursorPosition = note.length
        } else {
            takeFocus()
        }
    }
    Keys.onTabPressed: event => { focusOrder.move(block, 1); event.accepted = true }
    Keys.onBacktabPressed: event => { focusOrder.move(block, -1); event.accepted = true }

    // Focus on the block itself, not on the note box a FocusScope would
    // hand it back to, so 1-9 pick options again.
    function takeFocus() {
        note.focus = false
        block.forceActiveFocus()
    }

    // single and confirm keep one pick (pressing it again clears it); multi
    // toggles each option.
    function choose(id) {
        let next
        if (kind === "multi") {
            next = selected.slice()
            const at = next.indexOf(id)
            if (at >= 0) next.splice(at, 1)
            else next.push(id)
        } else {
            next = selected.length === 1 && selected[0] === id ? [] : [id]
        }
        backend.setDraft(key + "#sel", next.join(","))
    }

    function pick(n) {
        if (answered || n < 1 || n > options.length) return
        choose(options[n - 1].id)
    }

    function isSubmitKey(event) {
        return (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
               && (event.modifiers & Qt.ControlModifier)
    }

    // What was sent, in the options' own words.
    function summary() {
        const last = backend.lastAnswer(agent, qid)
        const parts = (last.answer || []).map(id => {
            const option = options.find(o => o.id === id)
            return option ? option.label : id
        })
        if (last.text) parts.push("“" + last.text + "”")
        const images = (last.images || []).length
        if (images) parts.push(qsTr("%n images", "", images))
        return parts.join(" · ")
    }

    Keys.onPressed: event => {
        // Keys a text box didn't use, or behind help or a popup: not ours.
        if (win.typing() || win.overlayOpen) return
        if (isSubmitKey(event)) {
            block.submitRequested()
            event.accepted = true
            return
        }
        const plain = !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))
        if (plain && (event.key === Qt.Key_Down || event.key === Qt.Key_Up)) {
            focusOrder.moveOpen(block, event.key === Qt.Key_Down ? 1 : -1)
            event.accepted = true
            return
        }
        const enter = event.key === Qt.Key_Return || event.key === Qt.Key_Enter
        if (answered) {
            // The card's other drafted answers still go with Enter.
            if (plain && enter) {
                block.submitRequested()
                event.accepted = true
            } else if (plain && (event.key === Qt.Key_N || event.key === Qt.Key_T)) {
                win.toast(qsTr("Already sent: Change reopens it"))
                event.accepted = true
            }
            return
        }
        if (event.key >= Qt.Key_1 && event.key <= Qt.Key_9 && plain) {
            pick(event.key - Qt.Key_0)
            cursor = event.key - Qt.Key_1 < options.length ? event.key - Qt.Key_1 : cursor
            event.accepted = true
        } else if (plain && (event.key === Qt.Key_Left || event.key === Qt.Key_Right) && options.length > 0) {
            const step = (event.key === Qt.Key_Right) !== (LayoutMirroring.enabled === true) ? 1 : -1
            cursor = cursor < 0 ? (step > 0 ? 0 : options.length - 1)
                                : Math.max(0, Math.min(options.length - 1, cursor + step))
            event.accepted = true
        } else if (plain && event.key === Qt.Key_Space && options.length > 0) {
            if (cursor < 0) cursor = 0
            choose(options[cursor].id)
            event.accepted = true
        } else if (plain && (event.key === Qt.Key_N || event.key === Qt.Key_T) && hasNote) {
            note.forceActiveFocus()
            event.accepted = true
        } else if (plain && (event.key === Qt.Key_N || event.key === Qt.Key_T)) {
            win.toast(qsTr("This question takes no note"))
            event.accepted = true
        } else if (plain && enter) {
            // A text question with nothing written yet: Enter goes in to write.
            if (kind === "text" && !drafted) note.forceActiveFocus()
            else block.submitRequested()
            event.accepted = true
        }
    }

    Rectangle {
        id: frame
        width: parent.width
        implicitHeight: content.implicitHeight + 20
        radius: Math.min(6, theme.radius)
        color: theme.surfaceDark
        border.width: block.activeFocus ? 2 : 1
        border.color: block.activeFocus ? theme.accent
                    : block.drafted && !block.answered ? Qt.alpha(theme.accent, 0.45)
                    : Qt.alpha(theme.foreground, 0.06)
        // The keyboard's question: a ring outside the frame, unmistakable
        // next to a drafted (accent-tinted) one.
        Rectangle {
            visible: block.activeFocus
            anchors.fill: parent
            anchors.margins: -4
            radius: parent.radius + 3
            color: "transparent"
            border.width: 2
            border.color: theme.brightForeground
            opacity: 0.85
        }

        ColumnLayout {
            id: content
            x: 10
            y: 10
            width: parent.width - 20
            spacing: 8

            Text {
                Layout.fillWidth: true
                text: block.question.text || ""
                color: block.answered ? theme.muted : theme.brightForeground
                font.pixelSize: 14
                font.weight: Font.Medium
                wrapMode: Text.Wrap
            }

            // Sent: what went out, and whether master has it yet.
            RowLayout {
                visible: block.answered
                Layout.fillWidth: true
                spacing: 8
                Rectangle {
                    implicitWidth: stateLabel.implicitWidth + 14
                    implicitHeight: 22
                    radius: Math.min(4, theme.radius)
                    color: block.answerState === "sent" ? Qt.alpha(theme.green, 0.18) : Qt.alpha(theme.yellow, 0.18)
                    Text {
                        id: stateLabel
                        anchors.centerIn: parent
                        text: block.answerState === "sent" ? qsTr("✓ Sent, waiting for master") : qsTr("⏳ Pending delivery")
                        color: block.answerState === "sent" ? theme.green : theme.yellow
                        font.pixelSize: 12
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: block.answered && backend.revision >= 0 ? block.summary() : ""
                    color: theme.foreground
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }
                ChoiceButton {
                    text: qsTr("Change")
                    onClicked: { backend.reopen(block.agent, block.qid); block.takeFocus() }
                }
            }

            // single and confirm: one pick, shown filled.
            Flow {
                visible: !block.answered && (block.kind === "single" || block.kind === "confirm")
                Layout.fillWidth: true
                spacing: 6
                Repeater {
                    model: block.kind === "multi" ? [] : block.options
                    delegate: ChoiceButton {
                        required property var modelData
                        required property int index
                        maxWidth: content.width
                        selected: block.selected.indexOf(modelData.id) >= 0
                        // A confirm's first option is its primary action.
                        recommended: modelData.recommended === true || (block.kind === "confirm" && index === 0)
                        hint: index < 9 ? String(index + 1) : ""
                        cursor: block.activeFocus && block.cursor === index
                        text: modelData.label
                        mark: modelData.recommended === true ? "★" : ""
                        ToolTip.visible: hovered && (modelData.recommended === true || cut)
                        ToolTip.text: (cut ? text + (modelData.recommended === true ? "\n" : "") : "")
                                      + (modelData.recommended === true ? qsTr("Master recommends this") : "")
                        onClicked: block.choose(modelData.id)
                    }
                }
            }

            // multi: checkboxes.
            ColumnLayout {
                visible: !block.answered && block.kind === "multi"
                Layout.fillWidth: true
                spacing: 0
                Repeater {
                    model: block.kind === "multi" ? block.options : []
                    delegate: WrapCheckBox {
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true
                        Layout.maximumWidth: content.width
                        hint: index < 9 ? String(index + 1) : ""
                        text: modelData.label
                        mark: modelData.recommended === true ? "★" : ""
                        checked: block.selected.indexOf(modelData.id) >= 0
                        cursor: block.activeFocus && block.cursor === index
                        font.weight: modelData.recommended === true ? Font.DemiBold : Font.Normal
                        labelColor: modelData.recommended === true ? theme.accent : theme.foreground
                        Material.foreground: labelColor
                        focusPolicy: Qt.NoFocus
                        onClicked: block.choose(modelData.id)
                    }
                }
            }

            // HQ plugin: what kind of answer this is, only while the plugin is on.
            // Master never sees it; HQ keeps policy/decision/preference as
            // proposed for the user to confirm later.
            ColumnLayout {
                id: typePicker
                readonly property var types: ["event", "policy", "decision", "approval", "preference", "one-off"]
                readonly property string current: {
                    if (backend.draftRevision < 0) return ""
                    const picked = backend.draft(block.key + "#type")
                    return picked !== "" ? picked : (question.type || "event")
                }
                visible: backend.hq.wanted && !block.answered
                Layout.fillWidth: true
                spacing: 2
                RowLayout {
                    spacing: 8
                    Text {
                        text: qsTr("Type")
                        color: theme.muted
                        font.pixelSize: 12
                    }
                    ComboBox {
                        id: typeBox
                        focusPolicy: Qt.NoFocus
                        implicitHeight: 30
                        model: typePicker.types.map(t => t === "event" ? qsTr("event (no type)") : t)
                        currentIndex: Math.max(0, typePicker.types.indexOf(typePicker.current))
                        onActivated: index => {
                            backend.setDraft(block.key + "#type", typePicker.types[index])
                            // A pick breaks the binding; restore it so the box follows the draft (cleared on submit).
                            currentIndex = Qt.binding(() => Math.max(0, typePicker.types.indexOf(typePicker.current)))
                        }
                        Accessible.name: qsTr("Type of this answer")
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("policy/decision/preference: kept in HQ as proposed, for you to confirm later")
                    color: theme.muted
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                }
            }

            // The note (or the answer, for a text question), with images.
            Item {
                visible: !block.answered && block.hasNote
                Layout.fillWidth: true
                implicitHeight: noteColumn.implicitHeight

                ColumnLayout {
                    id: noteColumn
                    width: parent.width
                    spacing: 6
                    NoteField {
                        id: note
                        Layout.fillWidth: true
                        // Tab moves between questions; N (or Enter on a text
                        // question) goes into the box.
                        activeFocusOnTab: false
                        placeholderText: block.kind === "text"
                                         ? qsTr("Your answer (paste or drop images here)")
                                         : qsTr("Optional note (paste or drop images here)")
                        text: backend.draft(block.key)
                        onTextChanged: backend.setDraft(block.key, text)
                        onActiveFocusChanged: if (activeFocus) win.focusMemo = {agent: block.agent, qid: block.qid, note: true}
                        Keys.onPressed: event => {
                            if (block.isSubmitKey(event)) {
                                block.submitRequested()
                                event.accepted = true
                            } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                block.takeFocus()
                                event.accepted = true
                            } else if (event.matches(StandardKey.Paste) && backend.pasteImage(block.key)) {
                                event.accepted = true
                            }
                        }
                        // Submitting clears the draft; follow it.
                        Connections {
                            target: backend
                            function onDraftsChanged() {
                                const saved = backend.draft(block.key)
                                if (note.text !== saved) note.text = saved
                            }
                        }
                    }
                    AttachmentChips {
                        Layout.fillWidth: true
                        key: block.key
                    }
                }
                ImageDropArea {
                    anchors.fill: parent
                    key: block.key
                }
            }
        }
    }
}
