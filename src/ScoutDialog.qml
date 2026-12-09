import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Scout (v0.15): the opportunities the scout agent finds (events,
// competitions, accelerators, grants, investors, programs, perks, calls for
// startups), soonest deadline first. The user marks each interested,
// applied, dismissed or done; scout.py records it and master is told
// (PROTOCOL.md section 21). Alerts since the tab was last opened show in a
// banner at the top; "Scan now" asks scout for a scan.
Popup {
    id: root
    readonly property var scout: backend.scout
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

    // open (new and interested) | applied | done | dismissed | expired | all
    property string filter: "open"
    property string kind: ""
    // Countries picked (several may be); none picked: every country.
    property var countries: []
    // Only this one (an alert in the banner was clicked); "" for the list.
    property string only: ""
    // Opened from the Decisions inbox (v0.18): that opportunity alone.
    // Applied once opened: onOpened (after the enter transition) resets the view.
    property string pendingOnly: ""
    function showOpportunity(id) {
        if (opened) {
            showOnly(id)
            return
        }
        pendingOnly = id
        open()
    }
    // Decided while the tab is open: still listed, so it doesn't vanish
    // under the pointer.
    property var keep: []
    property var expanded: ({})
    onFilterChanged: keep = []
    onKindChanged: keep = []
    onCountriesChanged: keep = []
    property string typingId: ""
    property int typingCursor: 0
    property real typingLostAt: 0
    onOpened: {
        filter = "open"
        kind = ""
        countries = []
        only = ""
        keep = []
        expanded = ({})
        typingId = ""
        flick.contentY = 0
        scout.watching = true
        if (pendingOnly !== "") {
            showOnly(pendingOnly)
            pendingOnly = ""
        }
    }
    onClosed: { scout.watching = false; pendingOnly = "" }

    readonly property var opps: {
        if (scout.revision < 0) return []
        const all = scout.list(only !== "" ? "all" : filter, only !== "" ? "" : kind, keep, only !== "" ? [] : countries)
        return only !== "" ? all.filter(o => o.id === only) : all
    }
    readonly property var kinds: scout.revision >= 0 ? scout.kinds() : []
    // A kind no longer present: back to any (its chip is gone).
    onKindsChanged: if (kind !== "" && kinds.indexOf(kind) < 0) kind = ""
    // Every country in the findings, counted within the status and kind shown.
    readonly property var countryList: scout.revision >= 0 ? scout.countries(filter, kind, keep) : []
    // A country no longer in any finding: dropped from the pick.
    onCountryListChanged: {
        const names = countryList.map(c => c.name)
        const still = countries.filter(c => names.indexOf(c) >= 0)
        if (still.length !== countries.length) countries = still
    }
    function toggleCountry(name) {
        const i = countries.indexOf(name)
        countries = i < 0 ? countries.concat([name]) : countries.filter(c => c !== name)
    }

    function noteKey(id) { return "scout#" + id }
    function decide(id, decision, version) {
        const note = backend.draftRevision >= 0 ? backend.draft(noteKey(id)) : ""
        typingId = ""
        if (backend.decideScout(id, decision, note, version) && keep.indexOf(id) < 0)
            keep = keep.concat([id])
    }
    function toggle(id) {
        let e = Object.assign({}, expanded)
        e[id] = !e[id]
        expanded = e
    }
    function showOnly(id) {
        only = id
        let e = Object.assign({}, expanded)
        e[id] = true
        expanded = e
        flick.contentY = 0
    }

    function statusText(status) {
        switch (status) {
        case "new": return qsTr("new")
        case "interested": return qsTr("interested")
        case "applied": return qsTr("applied")
        case "dismissed": return qsTr("dismissed")
        case "done": return qsTr("done")
        case "expired": return qsTr("expired")
        default: return status
        }
    }
    function statusColor(status) {
        switch (status) {
        case "interested": return theme.accent
        case "applied": return theme.green
        case "done": return theme.green
        case "dismissed": return theme.muted
        case "expired": return theme.muted
        default: return theme.yellow
        }
    }
    function kindText(kind) {
        switch (kind) {
        case "event": return qsTr("event")
        case "competition": return qsTr("competition")
        case "accelerator": return qsTr("accelerator")
        case "grant": return qsTr("grant")
        case "investor": return qsTr("investor")
        case "program": return qsTr("program")
        case "perk": return qsTr("perk")
        case "call": return qsTr("call for startups")
        case "media": return qsTr("media")
        case "other": return qsTr("other")
        default: return kind
        }
    }
    function dayText(d) {
        return Qt.locale().toString(new Date(d + "T12:00:00"), "d MMM yyyy")
    }
    function deadlineText(o) {
        if (o.deadline === "" && o.badDates) return qsTr("dates the app can't read: %1").arg(o.badDates)
        if (o.deadline === "") return qsTr("no deadline")
        const d = o.daysLeft
        const when = dayText(o.deadline)
        if (d < 0) return qsTr("%1 · closed %n days ago", "", -d).arg(when)
        if (d === 0) return qsTr("%1 · due today").arg(when)
        return qsTr("%1 · %n days left", "", d).arg(when)
    }
    function emptyText() {
        if (scout.revision >= 0 && scout.list("all", "").length === 0)
            return qsTr("No opportunities yet. The scout agent files them with scout.py new; Scan now asks it to look.")
        if (countries.length > 0)
            return qsTr("Nothing here in the countries picked. All countries shows the rest.")
        switch (filter) {
        case "open": return qsTr("Nothing to triage.")
        default: return qsTr("Nothing here.")
        }
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Text {
                text: qsTr("Scout")
                color: theme.brightForeground
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("%n new", "", root.scout.newCount)
                color: theme.muted
                font.pixelSize: 13
                elide: Text.ElideRight
            }
            Repeater {
                model: [["open", qsTr("To triage")], ["applied", qsTr("Applied")], ["done", qsTr("Done")],
                        ["dismissed", qsTr("Dismissed")], ["expired", qsTr("Expired")], ["all", qsTr("All")]]
                delegate: ChoiceButton {
                    required property var modelData
                    text: modelData[1]
                    selected: root.only === "" && root.filter === modelData[0]
                    Accessible.name: qsTr("Show %1").arg(modelData[1])
                    onClicked: { root.only = ""; root.filter = modelData[0]; flick.contentY = 0 }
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

        // Kinds present, and any.
        Flow {
            Layout.fillWidth: true
            visible: root.kinds.length > 1
            spacing: 6
            Repeater {
                model: [""].concat(root.kinds)
                delegate: ChoiceButton {
                    required property string modelData
                    text: modelData === "" ? qsTr("Any kind") : root.kindText(modelData)
                    selected: root.only === "" && root.kind === modelData
                    onClicked: { root.only = ""; root.kind = modelData; flick.contentY = 0 }
                }
            }
        }

        // Countries in the findings: several can be picked; none is all.
        Flow {
            Layout.fillWidth: true
            visible: root.countryList.length > 0
            spacing: 6
            ChoiceButton {
                text: qsTr("All countries")
                selected: root.only === "" && root.countries.length === 0
                onClicked: { root.only = ""; root.countries = []; flick.contentY = 0 }
            }
            Repeater {
                model: root.countryList
                delegate: ChoiceButton {
                    required property var modelData
                    readonly property string label: modelData.name === "Unknown" ? qsTr("Unknown") : modelData.name
                    hint: modelData.flag || ""
                    text: label
                    // The count beside it: "Morocco (1)" (apart, so a picked
                    // name in bold never breaks before it).
                    mark: "(" + Number(modelData.count).toLocaleString(Qt.locale(), "f", 0) + ")"
                    selected: root.only === "" && root.countries.indexOf(modelData.name) >= 0
                    Accessible.name: selected ? qsTr("%1, picked; click to leave it out").arg(label)
                                              : qsTr("Also show %1").arg(label)
                    onClicked: { root.only = ""; root.toggleCountry(modelData.name); flick.contentY = 0 }
                }
            }
        }

        // Scan now: queued until scout is idle (scout-daily.py --now).
        RowLayout {
            id: scanRow
            readonly property var sc: root.scout
            readonly property var scan: sc.scan
            readonly property string state: sc.scanState
            readonly property bool going: state === "queued" || state === "locked" || sc.scanStarting
            Layout.fillWidth: true
            visible: true
            spacing: 10
            Text {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.pixelSize: 13
                color: scanRow.sc.scanError !== "" || scanRow.state === "failed" ? theme.red
                     : scanRow.going ? theme.accent
                     : scanRow.state === "gave-up" || scanRow.state === "stopped" ? theme.yellow : theme.muted
                text: {
                    const S = scanRow.sc, s = scanRow.scan
                    const last = s.lastDate ? qsTr("Last daily scan: %1.").arg(s.lastDate) : qsTr("No daily scan yet.")
                    if (!S.scanAvailable) return S.scanWhyNot + " " + last
                    if (S.scanError !== "") return S.scanError + " " + last
                    if (S.scanStarting) return qsTr("Asking for a scan…")
                    switch (scanRow.state) {
                    case "locked": return qsTr("A scan is queued (started elsewhere). %1").arg(last)
                    case "queued": return (s.requestedAt ? qsTr("Scan queued until scout is idle (asked at %1)").arg(s.requestedAt)
                                                         : qsTr("Scan queued until scout is idle"))
                                          + (s.error ? qsTr("; last try: %1").arg(s.error) : s.logError ? qsTr("; the script logged: %1").arg(s.logError) : "")
                                          + ". " + last
                    case "sent": return qsTr("Scan sent to scout at %1. %2").arg(s.sentAt).arg(last)
                    case "failed": return qsTr("Scan failed: %1. %2").arg(s.error || qsTr("no reason given")).arg(last)
                    case "gave-up": return qsTr("Scan gave up: %1. %2").arg(s.error || qsTr("scout stayed busy")).arg(last)
                    case "stopped": return qsTr("The scan asked for stopped before scout got it. %1").arg(last)
                    default: return last
                    }
                }
            }
            ChoiceButton {
                visible: scanRow.sc.scanAvailable
                text: qsTr("Scan now")
                enabled: !scanRow.going
                onClicked: backend.startScoutScan()
            }
        }

        // Alerts since the tab was last opened (and while it's open).
        Rectangle {
            Layout.fillWidth: true
            visible: root.scout.banner.length > 0
            implicitHeight: bannerCol.implicitHeight + 20
            radius: Math.min(8, theme.radius)
            color: Qt.alpha(theme.accent, 0.12)
            border.color: Qt.alpha(theme.accent, 0.5)
            ColumnLayout {
                id: bannerCol
                anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
                spacing: 4
                RowLayout {
                    Layout.fillWidth: true
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("%n new alerts", "", root.scout.banner.length)
                        color: theme.accent
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    ChoiceButton {
                        text: qsTr("Hide")
                        onClicked: root.scout.dismissBanner()
                    }
                }
                Repeater {
                    model: root.scout.banner
                    delegate: Text {
                        id: alertLine
                        required property var modelData
                        Layout.fillWidth: true
                        text: "• " + modelData.id + " · " + modelData.title + " — " + modelData.reason
                              + (modelData.at ? "  (" + modelData.at + ")" : "")
                        textFormat: Text.PlainText
                        color: alertHover.hovered ? theme.brightForeground : theme.foreground
                        font.pixelSize: 13
                        font.underline: alertHover.hovered
                        wrapMode: Text.Wrap
                        HoverHandler { id: alertHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler { onTapped: root.showOnly(alertLine.modelData.id) }
                        Accessible.role: Accessible.Link
                        Accessible.name: qsTr("Show %1").arg(modelData.id)
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: root.only !== ""
            Text {
                text: qsTr("Showing %1 only.").arg(root.only)
                color: theme.muted
                font.pixelSize: 13
            }
            ChoiceButton {
                text: qsTr("Show the list")
                onClicked: root.only = ""
            }
            Item { Layout.fillWidth: true }
        }

        Text {
            Layout.fillWidth: true
            visible: !root.scout.canDecide
            text: root.scout.whyNoDecisions
            textFormat: Text.PlainText
            color: theme.yellow
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: root.scout.problems.length > 0
            text: root.scout.problems.join("\n")
            textFormat: Text.PlainText
            color: theme.red
            font.pixelSize: 13
            wrapMode: Text.Wrap
        }
        Text {
            Layout.fillWidth: true
            visible: root.opps.length === 0
            text: root.only !== "" ? qsTr("%1 isn't in the store any more.").arg(root.only) : root.emptyText()
            color: theme.muted
            font.pixelSize: 14
            topPadding: 20
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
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
                    model: root.opps
                    delegate: Rectangle {
                        id: opp
                        required property var modelData
                        readonly property string oid: modelData.id
                        readonly property bool isOpen: root.expanded[oid] === true
                        readonly property bool busy: modelData.phase === "deciding"
                        readonly property bool urgent: modelData.deadline !== "" && modelData.daysLeft >= 0 && modelData.daysLeft < 7
                                                       && (modelData.status === "new" || modelData.status === "interested")
                        readonly property string note: backend.draftRevision >= 0 ? backend.draft(root.noteKey(oid)) : ""
                        readonly property string delivery: backend.revision >= 0 ? backend.scoutDelivery(oid, modelData.status) : ""
                        width: list.width
                        height: body.implicitHeight + 24
                        radius: Math.min(8, theme.radius)
                        color: theme.surfaceDark
                        border.width: 1
                        border.color: opp.urgent ? Qt.alpha(theme.red, 0.6) : Qt.alpha(root.statusColor(modelData.status), 0.3)

                        ColumnLayout {
                            id: body
                            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 12 }
                            spacing: 6

                            // Title, status and id; a click opens the details.
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 10
                                Text {
                                    text: opp.isOpen ? "▾" : "▸"
                                    color: theme.muted
                                    font.pixelSize: 14
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: opp.modelData.title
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
                                    color: Qt.alpha(root.statusColor(opp.modelData.status), 0.18)
                                    Text {
                                        id: statusLabel
                                        anchors.centerIn: parent
                                        text: root.statusText(opp.modelData.status)
                                        color: root.statusColor(opp.modelData.status)
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                    }
                                }
                                Text { text: opp.oid; color: theme.muted; font.pixelSize: 12 }
                                TapHandler { onTapped: root.toggle(opp.oid) }
                                HoverHandler { cursorShape: Qt.PointingHandCursor }
                            }
                            // kind, org, fit, deadline, location, cost, source
                            Flow {
                                Layout.fillWidth: true
                                spacing: 10
                                Rectangle {
                                    implicitWidth: kindText.implicitWidth + 12
                                    implicitHeight: 20
                                    radius: Math.min(4, theme.radius)
                                    color: Qt.alpha(theme.foreground, 0.08)
                                    Text {
                                        id: kindText
                                        anchors.centerIn: parent
                                        text: root.kindText(opp.modelData.kind)
                                        textFormat: Text.PlainText
                                        color: theme.foreground
                                        font.pixelSize: 11
                                    }
                                }
                                Rectangle {
                                    visible: opp.modelData.verified === false
                                    implicitWidth: unverifiedText.implicitWidth + 12
                                    implicitHeight: 20
                                    radius: Math.min(4, theme.radius)
                                    color: Qt.alpha(theme.yellow, 0.18)
                                    Text {
                                        id: unverifiedText
                                        anchors.centerIn: parent
                                        text: qsTr("unverified")
                                        color: theme.yellow
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                    }
                                    HoverHandler { id: unverifiedHover }
                                    ToolTip.visible: unverifiedHover.hovered
                                    ToolTip.text: qsTr("The official page couldn't be read; this rests on two or more independent reports.")
                                }
                                Text {
                                    visible: opp.modelData.org !== ""
                                    text: opp.modelData.org
                                    textFormat: Text.PlainText
                                    color: theme.foreground
                                    font.pixelSize: 13
                                }
                                Text {
                                    text: "●●●●●".slice(0, opp.modelData.fit) + "○○○○○".slice(0, 5 - opp.modelData.fit)
                                    color: theme.accent
                                    font.pixelSize: 12
                                    height: 20
                                    verticalAlignment: Text.AlignVCenter
                                    Accessible.name: qsTr("fit %1 of 5").arg(opp.modelData.fit)
                                    HoverHandler { id: fitHover }
                                    ToolTip.visible: fitHover.hovered
                                    ToolTip.text: qsTr("Fit %1 of 5").arg(opp.modelData.fit)
                                }
                                Text {
                                    text: "⏳ " + root.deadlineText(opp.modelData)
                                    textFormat: Text.PlainText
                                    color: opp.urgent ? theme.red : opp.modelData.badDates ? theme.yellow
                                         : opp.modelData.deadline === "" ? theme.muted : theme.foreground
                                    font.pixelSize: 13
                                    font.weight: opp.urgent ? Font.DemiBold : Font.Normal
                                }
                                // Where: one small tag per country, with its flag.
                                Repeater {
                                    model: opp.modelData.countries.length ? opp.modelData.countries : ["Unknown"]
                                    delegate: Rectangle {
                                        required property string modelData
                                        required property int index
                                        readonly property string flagText: opp.modelData.flags[index] || ""
                                        implicitWidth: countryText.implicitWidth + 12
                                        implicitHeight: 20
                                        radius: Math.min(4, theme.radius)
                                        color: Qt.alpha(theme.foreground, 0.08)
                                        Text {
                                            id: countryText
                                            anchors.centerIn: parent
                                            text: (flagText ? flagText + " " : "") + (modelData === "Unknown" && !opp.modelData.countries.length ? qsTr("country unknown") : modelData)
                                            textFormat: Text.PlainText
                                            color: modelData === "Unknown" && !opp.modelData.countries.length ? theme.muted : theme.foreground
                                            font.pixelSize: 11
                                        }
                                    }
                                }
                                Repeater {
                                    model: [opp.modelData.location ? "📍 " + opp.modelData.location : "",
                                            opp.modelData.cost ? "💳 " + opp.modelData.cost : "",
                                            opp.modelData.source ? qsTr("via %1").arg(opp.modelData.source) : ""].filter(t => t !== "")
                                    delegate: Text {
                                        required property string modelData
                                        text: modelData
                                        textFormat: Text.PlainText
                                        color: theme.muted
                                        font.pixelSize: 13
                                    }
                                }
                            }
                            // The details.
                            ColumnLayout {
                                Layout.fillWidth: true
                                visible: opp.isOpen
                                spacing: 6
                                Repeater {
                                    model: opp.isOpen ? [[qsTr("Summary"), opp.modelData.summary], [qsTr("Why it fits"), opp.modelData.why],
                                            [qsTr("Eligibility"), opp.modelData.eligibility], [qsTr("What we'd get"), opp.modelData.offer],
                                            [qsTr("What it takes"), opp.modelData.ask],
                                            [qsTr("Dates"), opp.modelData.start || opp.modelData.end
                                                 ? [opp.modelData.start, opp.modelData.end].filter(d => d).map(d => root.dayText(d)).join(" – ") : ""]]
                                            .filter(p => (p[1] || "") !== "") : []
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
                                // The official page, and the evidence; links open in the browser.
                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Repeater {
                                        model: opp.isOpen ? [{target: opp.modelData.url || opp.modelData.urlText, url: opp.modelData.url !== "", official: true}]
                                                            .filter(l => l.target).concat(opp.modelData.evidence) : []
                                        delegate: Rectangle {
                                            id: ev
                                            required property var modelData
                                            implicitWidth: Math.min(evText.implicitWidth + 16, body.width)
                                            implicitHeight: 26
                                            radius: Math.min(4, theme.radius)
                                            color: ev.modelData.official ? Qt.alpha(theme.accent, evHover.hovered ? 0.3 : 0.18)
                                                 : evHover.hovered && ev.modelData.url ? Qt.alpha(theme.accent, 0.16) : Qt.alpha(theme.foreground, 0.07)
                                            Text {
                                                id: evText
                                                anchors { left: parent.left; right: parent.right; leftMargin: 8; rightMargin: 8; verticalCenter: parent.verticalCenter }
                                                text: (ev.modelData.official ? (ev.modelData.url ? qsTr("Official page") + " ↗  " : qsTr("Official page (not a web link):") + "  ")
                                                       : ev.modelData.url ? "↗ " : "") + ev.modelData.target
                                                textFormat: Text.PlainText
                                                color: ev.modelData.url ? theme.accent : theme.muted
                                                font.pixelSize: 12
                                                font.weight: ev.modelData.official ? Font.DemiBold : Font.Normal
                                                elide: Text.ElideMiddle
                                            }
                                            HoverHandler { id: evHover; cursorShape: ev.modelData.url ? Qt.PointingHandCursor : Qt.ArrowCursor }
                                            TapHandler { enabled: ev.modelData.url === true; onTapped: backend.openLink(ev.modelData.target, "url") }
                                            ToolTip.visible: evHover.hovered && (evText.truncated || !ev.modelData.url)
                                            ToolTip.text: ev.modelData.url ? ev.modelData.target : qsTr("%1 (not a web link)").arg(ev.modelData.target)
                                            Accessible.role: Accessible.Link
                                            Accessible.name: ev.modelData.target
                                        }
                                    }
                                }
                                Text {
                                    Layout.fillWidth: true
                                    visible: opp.modelData.decidedAt !== "" || opp.modelData.userNote !== ""
                                    text: qsTr("%1 %2").arg(root.statusText(opp.modelData.status)).arg(opp.modelData.decidedAt.slice(0, 10))
                                          + (opp.modelData.userNote ? " · “" + opp.modelData.userNote + "”" : "")
                                    textFormat: Text.PlainText
                                    color: theme.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }
                            }
                            // What became of the decision.
                            Text {
                                Layout.fillWidth: true
                                visible: text !== ""
                                text: opp.busy ? qsTr("Recording…")
                                    : opp.modelData.phase === "sent" ? qsTr("Recorded and sent to %1; the file doesn't show it yet.").arg(backend.target)
                                    : opp.delivery === "pending" ? qsTr("Recorded; waiting to reach %1 (it's in the outbox).").arg(backend.target)
                                    : opp.delivery === "delivered" && root.keep.indexOf(opp.oid) >= 0 ? qsTr("Recorded and sent to %1.").arg(backend.target)
                                    : ""
                                textFormat: Text.PlainText
                                color: opp.delivery === "pending" || opp.modelData.phase === "sent" ? theme.yellow : theme.muted
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                visible: opp.delivery === "unsent"
                                spacing: 8
                                Text {
                                    Layout.fillWidth: true
                                    text: backend.revision >= 0 ? backend.scoutUnsentError(opp.oid) : ""
                                    textFormat: Text.PlainText
                                    color: theme.red
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }
                                ChoiceButton {
                                    text: qsTr("Send to %1 again").arg(backend.target)
                                    primary: true
                                    onClicked: backend.resendScout(opp.oid)
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: opp.modelData.error !== ""
                                text: qsTr("Nothing was sent to %1: %2").arg(backend.target).arg(opp.modelData.error)
                                textFormat: Text.PlainText
                                color: theme.red
                                font.pixelSize: 12
                                wrapMode: Text.Wrap
                            }
                            // Note and decisions.
                            RowLayout {
                                Layout.fillWidth: true
                                visible: root.scout.canDecide
                                spacing: 8
                                TextField {
                                    id: noteField
                                    Layout.fillWidth: true
                                    placeholderText: qsTr("Note (optional)")
                                    text: opp.note
                                    enabled: !opp.busy
                                    selectByMouse: true
                                    maximumLength: 1000
                                    onTextEdited: { backend.setDraft(root.noteKey(opp.oid), text); root.typingCursor = cursorPosition }
                                    onCursorPositionChanged: if (activeFocus) root.typingCursor = cursorPosition
                                    onActiveFocusChanged: {
                                        if (activeFocus) { root.typingId = opp.oid; root.typingCursor = cursorPosition }
                                        else if (root.typingId === opp.oid) root.typingLostAt = Date.now()
                                    }
                                    Component.onDestruction: if (root.typingId === opp.oid && activeFocus) root.typingLostAt = Date.now()
                                    Component.onCompleted: {
                                        if (root.opened && root.typingId === opp.oid && Date.now() - root.typingLostAt < 300) {
                                            forceActiveFocus()
                                            cursorPosition = Math.min(root.typingCursor, length)
                                        }
                                    }
                                    Accessible.name: qsTr("Note on %1").arg(opp.oid)
                                }
                                Repeater {
                                    model: [["interested", qsTr("Interested"), "interested"], ["applied", qsTr("Applied"), "applied"],
                                            ["dismiss", qsTr("Dismiss"), "dismissed"], ["done", qsTr("Done"), "done"]]
                                    delegate: ChoiceButton {
                                        required property var modelData
                                        text: modelData[1]
                                        primary: modelData[0] === "interested" && opp.modelData.status === "new"
                                        // Not the status it already has; not Interested once the
                                        // deadline has passed (scout.py expire would undo it).
                                        readonly property bool closed: modelData[0] === "interested"
                                            && (opp.modelData.status === "expired" || (opp.modelData.deadline !== "" && opp.modelData.daysLeft < 0))
                                        enabled: !opp.busy && !closed && opp.modelData.phase !== "sent" && opp.modelData.status !== modelData[2]
                                        ToolTip.visible: closed && hovered
                                        ToolTip.text: qsTr("Its deadline has passed: the next scan would mark it expired again.")
                                        Accessible.name: qsTr("%1: %2").arg(opp.oid).arg(modelData[1])
                                        onClicked: root.decide(opp.oid, modelData[0], opp.modelData.version)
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
