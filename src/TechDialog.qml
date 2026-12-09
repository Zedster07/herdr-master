import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Tech watch (v0.14): what the agents propose to adopt, upgrade, replace or
// drop, and why, grouped by agent. The user approves, declines or asks for
// more; techwatch.py records it and master is told (PROTOCOL.md section 20).
Popup {
    id: root
    readonly property var tech: backend.tech
    anchors.centerIn: parent
    width: Math.min(1100, win.width - 40)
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

    // proposed (with needs-info: not decided yet) | approved | declined | all
    property string filter: "proposed"
    // Decided while the view is open: still listed, so a request doesn't
    // vanish under the pointer the moment it's approved.
    property var keep: []
    // Another filter: only the Proposed list holds decided ones in place.
    onFilterChanged: keep = []
    // The note box being typed in, so a refresh (which rebuilds the
    // requests) gives it its focus and cursor back.
    property string typingId: ""
    property int typingCursor: 0
    property real typingLostAt: 0  // focus left the box: by a rebuild only if just now
    // Opened from the Decisions inbox (v0.18): that request is scrolled to and outlined.
    property string ringId: ""
    // Applied once opened: onOpened (after the enter transition) resets the view.
    property string pendingRing: ""
    function showRequest(id) {
        if (opened) {
            filter = "proposed"
            ringId = id
            return
        }
        pendingRing = id
        open()
    }
    onOpened: {
        ringId = pendingRing
        pendingRing = ""
        filter = "proposed"
        keep = []
        typingId = ""
        flick.contentY = 0
        tech.watching = true
    }
    onClosed: { tech.watching = false; confirmResearch.close(); pendingRing = "" }

    readonly property var groups: tech.revision >= 0 ? tech.groups(filter, keep) : []

    function noteKey(id) { return "tech#" + id }
    // Esc: the confirm step first, then the view.
    function closeInner() {
        if (!confirmResearch.opened) return false
        confirmResearch.close()
        return true
    }
    // The confirm step, opened from outside (the screenshot harness, tests).
    function askResearch() { confirmResearch.ask() }
    function decide(id, decision, version) {
        const note = backend.draftRevision >= 0 ? backend.draft(noteKey(id)) : ""
        typingId = ""
        if (backend.decideTech(id, decision, note, version) && keep.indexOf(id) < 0)
            keep = keep.concat([id])
    }

    function statusText(status) {
        switch (status) {
        case "proposed": return qsTr("proposed")
        case "approved": return qsTr("approved")
        case "declined": return qsTr("declined")
        case "needs-info": return qsTr("needs info")
        default: return status
        }
    }
    function statusColor(status) {
        switch (status) {
        case "approved": return theme.green
        case "declined": return theme.red
        case "needs-info": return theme.yellow
        default: return theme.accent
        }
    }
    function kindText(kind) {
        switch (kind) {
        case "adopt": return qsTr("adopt")
        case "upgrade": return qsTr("upgrade")
        case "replace": return qsTr("replace")
        case "drop": return qsTr("drop")
        case "practice": return qsTr("practice")
        default: return kind
        }
    }
    function emptyText() {
        switch (filter) {
        case "proposed": return qsTr("Nothing waiting for a decision.")
        case "approved": return qsTr("Nothing approved yet.")
        case "declined": return qsTr("Nothing declined.")
        default: return qsTr("No requests yet. Agents propose them with techwatch.py new.")
        }
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Text {
                text: qsTr("Tech")
                color: theme.brightForeground
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("%n waiting for you", "", root.tech.proposedCount)
                color: theme.muted
                font.pixelSize: 13
                elide: Text.ElideRight
            }
            Repeater {
                model: [["proposed", qsTr("Proposed")], ["approved", qsTr("Approved")],
                        ["declined", qsTr("Declined")], ["all", qsTr("All")]]
                delegate: ChoiceButton {
                    required property var modelData
                    text: modelData[1]
                    selected: root.filter === modelData[0]
                    Accessible.name: qsTr("Show %1").arg(modelData[1])
                    onClicked: { root.filter = modelData[0]; flick.contentY = 0 }
                }
            }
            Button {
                text: qsTr("Close")
                flat: true
                font.capitalization: Font.MixedCase
                implicitHeight: 36
                onClicked: root.close()
            }
        }
        // Research run (v0.14.1): ask the agents to look for technology
        // worth proposing now; busy ones are asked once they're idle.
        RowLayout {
            id: researchRow
            readonly property var research: backend.research
            readonly property var run: research.run
            readonly property string state: research.state
            readonly property bool going: state === "running" || state === "locked" || research.starting
            function names(list) {
                const shown = list.slice(0, 4).join(", ")
                return list.length > 4 ? shown + ", …" : shown
            }
            // "bugfix (last error: timed out)" for a queued agent whose
            // prompt failed; the agents with one come first.
            function queuedNames(list, errors) {
                const withError = list.filter(a => errors[a]), rest = list.filter(a => !errors[a])
                const shown = withError.map(a => qsTr("%1 (last error: %2)").arg(a).arg(errors[a].reason)).concat(rest)
                return names(shown)
            }
            Layout.fillWidth: true
            visible: research.available || research.whyNot !== ""
            spacing: 10
            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.pixelSize: 13
                color: researchRow.research.error !== "" ? theme.red
                     : researchRow.going ? theme.accent
                     : researchRow.state === "gave-up" || researchRow.state === "stopped"
                       || (researchRow.run.failed || []).length > 0 ? theme.yellow : theme.muted
                text: {
                    const r = researchRow.run
                    const R = researchRow.research
                    if (!R.available) return R.whyNot
                    if (R.error !== "") return R.error
                    if (R.starting) return qsTr("Starting a research run…")
                    if (researchRow.state === "locked") return qsTr("A research run is going (started elsewhere); its progress shows once it has written it.")
                    const sent = (r.sent || []).length, queued = r.queued || [], gone = r.gone || []
                    let parts = [qsTr("%n sent", "", sent)]
                    const errors = r.errors || ({}), failed = r.failed || []
                    if (queued.length > 0) parts.push(qsTr("%n queued (%1)", "", queued.length).arg(researchRow.queuedNames(queued, errors)))
                    if (failed.length > 0)
                        parts.push(qsTr("failed: %1").arg(failed.map(a => errors[a] ? qsTr("%1 (%2)").arg(a).arg(errors[a].reason) : a).join(", ")))
                    if (gone.length > 0) parts.push(qsTr("%n not running", "", gone.length))
                    const times = (r.sent || []).map(x => x.agent + " " + x.at).join(", ")
                    if ((r.requested || []).length === 0 && researchRow.state !== "") parts = [qsTr("nobody was asked")]
                    if ((r.notAsked || []).length > 0)
                        parts.push(qsTr("%n chosen not asked (no role in techwatch's team.json: %1)", "", r.notAsked.length).arg(researchRow.names(r.notAsked)))
                    switch (researchRow.state) {
                    case "running":
                        return qsTr("Research run: %1").arg(parts.join(" · ")) + (times ? "\n" + times : "")
                    case "done":
                        return qsTr("Last research run done at %1: %2").arg(r.endedAt).arg(parts.join(" · "))
                    case "gave-up":
                        return qsTr("Last research run gave up at %1, after %2 hours: %3").arg(r.endedAt).arg(R.maxHours).arg(parts.join(" · "))
                    case "stopped":
                        return qsTr("The research run started at %1 stopped before finishing: %2").arg(r.startedAt).arg(parts.join(" · "))
                    default:
                        return qsTr("Ask the agents to look for technology worth proposing.")
                    }
                }
            }
            ChoiceButton {
                visible: researchRow.research.available
                text: qsTr("Start research run")
                enabled: !researchRow.going
                onClicked: confirmResearch.ask()
            }
        }

        Text {
            Layout.fillWidth: true
            visible: !root.tech.canDecide
            text: root.tech.whyNoDecisions
            textFormat: Text.PlainText
            color: theme.yellow
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: root.tech.problems.length > 0
            text: root.tech.problems.join("\n")
            textFormat: Text.PlainText
            color: theme.red
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: root.groups.length === 0
            text: root.emptyText()
            color: theme.muted
            font.pixelSize: 14
            topPadding: 20
            horizontalAlignment: Text.AlignHCenter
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
                spacing: 22
                Repeater {
                    model: root.groups
                    delegate: Column {
                        id: group
                        required property var modelData
                        width: list.width
                        spacing: 10
                        // emoji, agent, role title
                        Row {
                            spacing: 8
                            Text { text: group.modelData.emoji || "•"; font.pixelSize: 20 }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                text: group.modelData.agent
                                textFormat: Text.PlainText
                                color: theme.brightForeground
                                font.pixelSize: 16
                                font.weight: Font.DemiBold
                            }
                            Text {
                                anchors.verticalCenter: parent.verticalCenter
                                visible: (group.modelData.roleTitle || "") !== ""
                                text: "· " + group.modelData.roleTitle
                                textFormat: Text.PlainText
                                color: theme.muted
                                font.pixelSize: 14
                            }
                        }
                        Repeater {
                            model: group.modelData.requests
                            delegate: Rectangle {
                                id: req
                                required property var modelData
                                readonly property string rid: modelData.id
                                readonly property bool open: modelData.status === "proposed" || modelData.status === "needs-info"
                                readonly property bool busy: modelData.phase === "deciding"
                                readonly property string note: backend.draftRevision >= 0 ? backend.draft(root.noteKey(rid)) : ""
                                readonly property string delivery: backend.revision >= 0 ? backend.techDelivery(rid, modelData.status) : ""
                                width: group.width
                                height: body.implicitHeight + 28
                                radius: Math.min(8, theme.radius)
                                color: theme.surfaceDark
                                border.width: ringed ? 2 : 1
                                border.color: ringed ? theme.accent : Qt.alpha(root.statusColor(modelData.status), req.open ? 0.45 : 0.2)
                                readonly property bool ringed: root.ringId !== "" && root.ringId === rid
                                function scrollHere() {
                                    const p = req.mapToItem(list, 0, 0)
                                    flick.contentY = Math.max(0, Math.min(flick.contentHeight - flick.height, p.y - 8))
                                }
                                onRingedChanged: if (ringed) Qt.callLater(scrollHere)
                                Component.onCompleted: if (ringed) Qt.callLater(scrollHere)

                                ColumnLayout {
                                    id: body
                                    anchors { left: parent.left; right: parent.right; top: parent.top; margins: 14 }
                                    spacing: 8

                                    // Title, status and id.
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 10
                                        Text {
                                            Layout.fillWidth: true
                                            text: req.modelData.title
                                            textFormat: Text.PlainText
                                            color: theme.brightForeground
                                            font.pixelSize: 15
                                            font.weight: Font.DemiBold
                                            wrapMode: Text.Wrap
                                        }
                                        Rectangle {
                                            implicitWidth: statusLabel.implicitWidth + 14
                                            implicitHeight: 22
                                            radius: 11
                                            color: Qt.alpha(root.statusColor(req.modelData.status), 0.18)
                                            Text {
                                                id: statusLabel
                                                anchors.centerIn: parent
                                                text: root.statusText(req.modelData.status)
                                                color: root.statusColor(req.modelData.status)
                                                font.pixelSize: 11
                                                font.weight: Font.DemiBold
                                            }
                                        }
                                        Text { text: req.rid; color: theme.muted; font.pixelSize: 12 }
                                    }
                                    // current → proposed, kind, effort, scope
                                    Flow {
                                        Layout.fillWidth: true
                                        spacing: 10
                                        Text {
                                            text: (req.modelData.current ? req.modelData.current + "  →  " : "") + req.modelData.technology
                                            textFormat: Text.PlainText
                                            color: theme.accent
                                            font.pixelSize: 14
                                            font.weight: Font.Medium
                                        }
                                        Repeater {
                                            model: [root.kindText(req.modelData.kind),
                                                    req.modelData.effort ? qsTr("effort %1").arg(req.modelData.effort) : ""].filter(t => t !== "")
                                            delegate: Rectangle {
                                                required property string modelData
                                                implicitWidth: chipText.implicitWidth + 12
                                                implicitHeight: 20
                                                radius: Math.min(4, theme.radius)
                                                color: Qt.alpha(theme.foreground, 0.08)
                                                Text {
                                                    id: chipText
                                                    anchors.centerIn: parent
                                                    text: parent.modelData
                                                    textFormat: Text.PlainText
                                                    color: theme.foreground
                                                    font.pixelSize: 11
                                                }
                                            }
                                        }
                                        Text {
                                            visible: (req.modelData.scope || "") !== ""
                                            text: qsTr("in %1").arg(req.modelData.scope)
                                            textFormat: Text.PlainText
                                            color: theme.muted
                                            font.pixelSize: 12
                                        }
                                    }
                                    // Filed although a similar request exists: why it differs.
                                    Text {
                                        Layout.fillWidth: true
                                        visible: (req.modelData.distinctNote || "") !== ""
                                        text: qsTr("Not a duplicate: %1").arg(req.modelData.distinctNote || "")
                                        textFormat: Text.PlainText
                                        color: theme.muted
                                        font.pixelSize: 12
                                        font.italic: true
                                        wrapMode: Text.Wrap
                                    }
                                    // Why, benefit, maturity, risk: in full.
                                    Repeater {
                                        model: [[qsTr("Why"), req.modelData.why], [qsTr("Benefit"), req.modelData.benefit],
                                                [qsTr("Maturity"), req.modelData.maturity], [qsTr("Risk"), req.modelData.risk]]
                                                .filter(p => (p[1] || "") !== "")
                                        delegate: ColumnLayout {
                                            required property var modelData
                                            Layout.fillWidth: true
                                            spacing: 2
                                            Text {
                                                text: parent.modelData[0]
                                                color: theme.muted
                                                font.pixelSize: 11
                                                font.weight: Font.DemiBold
                                                font.capitalization: Font.AllUppercase
                                            }
                                            Text {
                                                Layout.fillWidth: true
                                                text: parent.modelData[1]
                                                textFormat: Text.PlainText
                                                color: theme.foreground
                                                font.pixelSize: 13
                                                wrapMode: Text.Wrap
                                            }
                                        }
                                    }
                                    // Evidence: links open in the browser, paths as card links do.
                                    Flow {
                                        Layout.fillWidth: true
                                        visible: req.modelData.evidence.length > 0
                                        spacing: 6
                                        Text {
                                            text: qsTr("Evidence")
                                            color: theme.muted
                                            font.pixelSize: 11
                                            font.weight: Font.DemiBold
                                            font.capitalization: Font.AllUppercase
                                            height: 24
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                        Repeater {
                                            model: req.modelData.evidence
                                            delegate: Rectangle {
                                                id: ev
                                                required property var modelData
                                                readonly property bool clickable: modelData.kind !== "text"
                                                implicitWidth: Math.min(evText.implicitWidth + 16, body.width)
                                                implicitHeight: 24
                                                radius: Math.min(4, theme.radius)
                                                color: evHover.hovered && clickable ? Qt.alpha(theme.accent, 0.16) : Qt.alpha(theme.foreground, 0.07)
                                                Text {
                                                    id: evText
                                                    anchors { left: parent.left; right: parent.right; leftMargin: 8; rightMargin: 8; verticalCenter: parent.verticalCenter }
                                                    text: (ev.modelData.kind === "url" ? "↗ " : ev.clickable ? "📄 " : "") + ev.modelData.target
                                                    textFormat: Text.PlainText
                                                    color: ev.clickable ? theme.accent : theme.muted
                                                    font.pixelSize: 12
                                                    elide: Text.ElideMiddle
                                                }
                                                HoverHandler { id: evHover; cursorShape: ev.clickable ? Qt.PointingHandCursor : Qt.ArrowCursor }
                                                TapHandler { enabled: ev.clickable; onTapped: backend.openLink(ev.modelData.target, ev.modelData.kind) }
                                                ToolTip.visible: evHover.hovered && (evText.truncated || !ev.clickable)
                                                ToolTip.text: ev.clickable ? ev.modelData.target : qsTr("%1 (not a link or a full path)").arg(ev.modelData.target)
                                                Accessible.role: Accessible.Link
                                                Accessible.name: ev.modelData.target
                                            }
                                        }
                                    }
                                    // Other agents backing it (techwatch.py support), with their notes.
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        visible: (req.modelData.supporters || []).length > 0
                                        spacing: 6
                                        Text {
                                            text: (req.modelData.supporters || []).length === 1 ? qsTr("Backed by 1 agent")
                                                  : qsTr("Backed by %1 agents").arg((req.modelData.supporters || []).length)
                                            color: theme.muted
                                            font.pixelSize: 11
                                            font.weight: Font.DemiBold
                                            font.capitalization: Font.AllUppercase
                                        }
                                        Repeater {
                                            model: req.modelData.supporters || []
                                            delegate: ColumnLayout {
                                                id: sup
                                                required property var modelData
                                                // Read again when team.json changes.
                                                readonly property var role: backend.team.departments.length >= 0 ? backend.team.roleOf(modelData.agent) : ({})
                                                Layout.fillWidth: true
                                                spacing: 2
                                                Text {
                                                    Layout.fillWidth: true
                                                    text: (sup.role.emoji ? sup.role.emoji + " " : "") + sup.modelData.agent
                                                          + (sup.role.title ? " · " + sup.role.title : "")
                                                          + (sup.modelData.at ? "  " + sup.modelData.at.slice(0, 10) : "")
                                                    textFormat: Text.PlainText
                                                    color: theme.foreground
                                                    font.pixelSize: 13
                                                    font.weight: Font.Medium
                                                    wrapMode: Text.Wrap
                                                }
                                                Text {
                                                    Layout.fillWidth: true
                                                    Layout.leftMargin: 22
                                                    visible: sup.modelData.note !== ""
                                                    text: sup.modelData.note
                                                    textFormat: Text.PlainText
                                                    color: theme.foreground
                                                    font.pixelSize: 13
                                                    wrapMode: Text.Wrap
                                                }
                                                Flow {
                                                    Layout.fillWidth: true
                                                    Layout.leftMargin: 22
                                                    visible: sup.modelData.evidence.length > 0
                                                    spacing: 6
                                                    Repeater {
                                                        model: sup.modelData.evidence
                                                        delegate: Text {
                                                            id: sev
                                                            required property var modelData
                                                            readonly property bool clickable: modelData.kind !== "text"
                                                            width: Math.min(implicitWidth, body.width - 30)
                                                            text: (modelData.kind === "url" ? "↗ " : clickable ? "📄 " : "") + modelData.target
                                                            textFormat: Text.PlainText
                                                            color: clickable ? theme.accent : theme.muted
                                                            font.pixelSize: 12
                                                            elide: Text.ElideMiddle
                                                            HoverHandler { cursorShape: sev.clickable ? Qt.PointingHandCursor : Qt.ArrowCursor }
                                                            TapHandler { enabled: sev.clickable; onTapped: backend.openLink(sev.modelData.target, sev.modelData.kind) }
                                                            Accessible.role: Accessible.Link
                                                            Accessible.name: modelData.target
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    // The decision, and what became of it.
                                    Text {
                                        Layout.fillWidth: true
                                        visible: !req.open && (req.modelData.decidedAt || req.modelData.userNote)
                                        text: qsTr("%1 %2").arg(root.statusText(req.modelData.status)).arg((req.modelData.decidedAt || "").slice(0, 10))
                                              + (req.modelData.userNote ? " · “" + req.modelData.userNote + "”" : "")
                                        textFormat: Text.PlainText
                                        color: theme.muted
                                        font.pixelSize: 12
                                        wrapMode: Text.Wrap
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        visible: req.modelData.status === "needs-info" && req.modelData.userNote
                                        text: qsTr("You asked: “%1”").arg(req.modelData.userNote)
                                        textFormat: Text.PlainText
                                        color: theme.yellow
                                        font.pixelSize: 12
                                        wrapMode: Text.Wrap
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        visible: text !== ""
                                        text: req.busy ? qsTr("Recording the decision…")
                                            : req.modelData.phase === "sent" ? qsTr("Decided and sent to %1; the request's file doesn't show it yet.").arg(backend.target)
                                            : req.delivery === "pending" ? qsTr("Decided; waiting to reach %1 (it's in the outbox).").arg(backend.target)
                                            : req.delivery === "delivered" ? qsTr("Sent to %1, who passes it on to %2.").arg(backend.target).arg(req.modelData.agent)
                                            : ""
                                        textFormat: Text.PlainText
                                        color: req.delivery === "pending" || req.modelData.phase === "sent" ? theme.yellow : theme.muted
                                        font.pixelSize: 12
                                        wrapMode: Text.Wrap
                                    }
                                    // Recorded, but the outbox couldn't take the message.
                                    RowLayout {
                                        Layout.fillWidth: true
                                        visible: req.delivery === "unsent"
                                        spacing: 8
                                        Text {
                                            Layout.fillWidth: true
                                            text: backend.revision >= 0 ? backend.techUnsentError(req.rid) : ""
                                            textFormat: Text.PlainText
                                            color: theme.red
                                            font.pixelSize: 12
                                            wrapMode: Text.Wrap
                                        }
                                        ChoiceButton {
                                            text: qsTr("Send to %1 again").arg(backend.target)
                                            primary: true
                                            onClicked: backend.resendTech(req.rid)
                                        }
                                    }
                                    Text {
                                        Layout.fillWidth: true
                                        visible: req.modelData.error !== ""
                                        text: qsTr("Nothing was sent to %1: %2").arg(backend.target).arg(req.modelData.error)
                                        textFormat: Text.PlainText
                                        color: theme.red
                                        font.pixelSize: 12
                                        wrapMode: Text.Wrap
                                    }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        visible: req.open && root.tech.canDecide
                                        spacing: 8
                                        TextField {
                                            id: noteField
                                            Layout.fillWidth: true
                                            placeholderText: qsTr("Note (optional; needed to ask for more info)")
                                            text: req.note
                                            enabled: !req.busy
                                            selectByMouse: true
                                            maximumLength: 1000
                                            onTextEdited: { backend.setDraft(root.noteKey(req.rid), text); root.typingCursor = cursorPosition }
                                            onCursorPositionChanged: if (activeFocus) root.typingCursor = cursorPosition
                                            onActiveFocusChanged: {
                                                if (activeFocus) { root.typingId = req.rid; root.typingCursor = cursorPosition }
                                                else if (root.typingId === req.rid) root.typingLostAt = Date.now()
                                            }
                                            // Rebuilt while typing: remembered for the new box.
                                            Component.onDestruction: if (root.typingId === req.rid && activeFocus) root.typingLostAt = Date.now()
                                            Component.onCompleted: {
                                                if (root.opened && root.typingId === req.rid && Date.now() - root.typingLostAt < 300) {
                                                    forceActiveFocus()
                                                    cursorPosition = Math.min(root.typingCursor, length)
                                                }
                                            }
                                            Accessible.name: qsTr("Note on %1").arg(req.rid)
                                        }
                                        ChoiceButton {
                                            text: qsTr("Approve")
                                            primary: true
                                            enabled: !req.busy
                                            onClicked: root.decide(req.rid, "approve", req.modelData.version)
                                        }
                                        ChoiceButton {
                                            text: qsTr("Decline")
                                            enabled: !req.busy
                                            onClicked: root.decide(req.rid, "decline", req.modelData.version)
                                        }
                                        ChoiceButton {
                                            text: qsTr("Ask for more info")
                                            enabled: !req.busy && req.note.trim() !== ""
                                            onClicked: root.decide(req.rid, "needs-info", req.modelData.version)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // The confirm step, with the agents to ask (all by default).
    Popup {
        id: confirmResearch
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(560, root.width - 40)
        height: Math.min(implicitHeight, root.height - 40)
        modal: true
        focus: true
        // Not on a press outside: a double click on the button would open
        // and close it at once.
        closePolicy: Popup.CloseOnEscape
        padding: 18
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.surface
            radius: Math.min(10, theme.radius)
            border.color: Qt.alpha(theme.foreground, 0.2)
        }
        property var agents: []
        // Statuses and roles kept current while it's open; ticks are kept,
        // a new agent comes unticked.
        Connections {
            target: backend.team
            enabled: confirmResearch.opened
            function onLiveChanged() { confirmResearch.agents = backend.researchAgents() }
            function onChanged() { confirmResearch.agents = backend.researchAgents() }
        }
        property var picked: ({})
        readonly property var chosen: agents.filter(a => picked[a.agent]).map(a => a.agent)
        readonly property int busyCount: agents.filter(a => picked[a.agent] && a.status === "working").length
        readonly property int goneCount: agents.filter(a => picked[a.agent] && a.status === "stopped").length
        function ask() {
            agents = backend.researchAgents()
            let p = {}
            for (const a of agents) p[a.agent] = true
            picked = p
            open()
        }
        function toggle(agent) {
            let p = Object.assign({}, picked)
            p[agent] = !p[agent]
            picked = p
        }
        function statusText(status) {
            switch (status) {
            case "working": return qsTr("busy: queued until idle")
            case "stopped": return qsTr("not running")
            case "unknown": return ""
            default: return status
            }
        }
        contentItem: ColumnLayout {
            spacing: 12
            Text {
                text: qsTr("Start a research run?")
                color: theme.brightForeground
                font.pixelSize: 17
                font.weight: Font.DemiBold
            }
            Text {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.foreground
                font.pixelSize: 13
                text: confirmResearch.agents.length === 0
                      ? qsTr("No agent has a team role, so there's nobody to ask.")
                      : qsTr("Prompt %n agents now; busy ones are queued until idle (%1 hours at most).", "", confirmResearch.chosen.length - confirmResearch.goneCount).arg(backend.research.maxHours)
                        + (confirmResearch.busyCount > 0 ? " " + qsTr("%n of them busy right now.", "", confirmResearch.busyCount) : "")
                        + (confirmResearch.goneCount > 0 ? " " + qsTr("%n chosen aren't running: skipped.", "", confirmResearch.goneCount) : "")
            }
            ListView {
                id: agentList
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 320)
                clip: true
                model: confirmResearch.agents
                ScrollBar.vertical: ScrollBar {}
                delegate: CheckBox {
                    id: pick
                    required property var modelData
                    width: agentList.width
                    implicitHeight: 34
                    topPadding: 0
                    bottomPadding: 0
                    checked: confirmResearch.picked[modelData.agent] === true
                    onToggled: {
                        confirmResearch.toggle(modelData.agent)
                        // A click sets checked; All and None must still move it.
                        checked = Qt.binding(() => confirmResearch.picked[pick.modelData.agent] === true)
                    }
                    font.pixelSize: 13
                    text: (modelData.emoji ? modelData.emoji + " " : "") + modelData.agent
                          + (modelData.title ? " · " + modelData.title : "")
                          + (confirmResearch.statusText(modelData.status) ? "  (" + confirmResearch.statusText(modelData.status) + ")" : "")
                    contentItem: Text {
                        leftPadding: pick.indicator.width + pick.spacing
                        text: pick.text
                        textFormat: Text.PlainText
                        color: pick.modelData.status === "stopped" ? theme.muted : theme.foreground
                        font: pick.font
                        elide: Text.ElideRight
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                ChoiceButton {
                    text: qsTr("All")
                    onClicked: { let p = {}; for (const a of confirmResearch.agents) p[a.agent] = true; confirmResearch.picked = p }
                }
                ChoiceButton {
                    text: qsTr("None")
                    onClicked: confirmResearch.picked = ({})
                }
                Item { Layout.fillWidth: true }
                ChoiceButton {
                    text: qsTr("Cancel")
                    onClicked: confirmResearch.close()
                }
                ChoiceButton {
                    text: qsTr("Start")
                    primary: true
                    // Someone running to ask ("unknown" counts: herdr not read yet).
                    enabled: confirmResearch.chosen.length - confirmResearch.goneCount > 0
                             && !backend.research.starting && backend.research.state !== "running" && backend.research.state !== "locked"
                    onClicked: {
                        backend.startResearch(confirmResearch.chosen)
                        confirmResearch.close()
                    }
                }
            }
        }
    }
}
