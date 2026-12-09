import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Stories (v0.11): the speckit stories of the workspace, filtered by status,
// type and a search; one story's description and log; its status changed
// (re-read first, refused if another agent changed the file); and Start,
// which asks master for an agent (PROTOCOL.md section 16).
Popup {
    id: root
    readonly property var stories: backend.stories
    anchors.centerIn: parent
    width: Math.min(1200, win.width - 40)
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
    onOpened: {
        stories.watching = true
        root.reload()  // things changed while it was closed
        if (!stories.available && stories.folderPicked) {
            folderField.text = stories.folder
            folderField.forceActiveFocus()
        } else {
            search.forceActiveFocus()
        }
    }
    onClosed: {
        pickingFolder = false
        folderError = ""
        stories.watching = false
        root.confirmStart = ""
        root.statusError = ""
        root.changedOnDisk = false
        root.picked = false
        root.priorityPick = ""
        root.priorityError = ""
    }

    // Filters: statuses and priorities picked (none: all), a type ("": all),
    // the search; and the order.
    property var statusFilter: []
    property var priorityFilter: []
    property bool pickingFolder: false
    property string folderError: ""
    function useFolder(path) {
        // The story shown belongs to the old folder: let it go first, so the
        // reload the change triggers doesn't compare it with the new one.
        const before = root.selected
        root.show("")
        const why = root.stories.setFolder(path)
        root.folderError = why
        if (why !== "") {
            if (before !== "") root.show(before)
            return
        }
        root.pickingFolder = false
        if (root.stories.available)
            search.forceActiveFocus()
    }
    property string sortBy: "priority"  // priority | id | updated
    property string typeFilter: ""
    readonly property string query: search.text.trim().toLowerCase()
    property string selected: ""
    // The story as read from disk when shown, with its version.
    property var story: ({})
    property string confirmStart: ""
    property string statusError: ""
    property bool changedOnDisk: false

    function colorOf(status) {
        switch (status) {
        case "in-progress": return theme.accent
        case "blocked": return theme.red
        case "on-staging": return theme.green
        case "done": return Qt.alpha(theme.green, 0.6)
        default: return theme.muted
        }
    }
    // P0..P3, or "none" (missing, or a value that isn't one: sorted last, as stories.py does).
    function priorityOf(s) { return stories.priorities.indexOf(s.priority) >= 0 ? s.priority : "none" }
    function priorityColor(p) {
        switch (p) {
        case "P0": return theme.red
        case "P1": return theme.yellow
        case "P2": return theme.foreground
        case "P3": return theme.muted
        default: return theme.muted
        }
    }
    function idNumber(s) { return parseInt(String(s.id).slice(2), 10) || 0 }
    function ordered(list) {
        const rank = s => { const i = stories.priorities.indexOf(s.priority); return i < 0 ? 4 : i }
        const stat = s => { const i = stories.statuses.indexOf(s.status); return i < 0 ? 99 : i }
        const byFile = (a, b) => String(a.file) < String(b.file) ? -1 : String(a.file) > String(b.file) ? 1 : 0
        const out = list.slice()
        if (root.sortBy === "id")
            out.sort((a, b) => idNumber(b) - idNumber(a) || byFile(a, b))  // newest first
        else if (root.sortBy === "updated")
            out.sort((a, b) => (String(a.updated || "") < String(b.updated || "") ? 1 : String(a.updated || "") > String(b.updated || "") ? -1 : 0)
                            || idNumber(b) - idNumber(a) || byFile(a, b))
        else  // P0 first, then the status (as INDEX.md groups it), then the id
            out.sort((a, b) => rank(a) - rank(b) || stat(a) - stat(b) || idNumber(a) - idNumber(b) || byFile(a, b))
        // (Every order ends in the file, so two files with one id don't swap on each change.)
        return out
    }
    function matches(s) {
        if (root.statusFilter.length && root.statusFilter.indexOf(s.status) < 0) return false
        if (root.priorityFilter.length && root.priorityFilter.indexOf(priorityOf(s)) < 0) return false
        if (root.typeFilter !== "" && s.type !== root.typeFilter) return false
        if (root.query === "") return true
        return (s.id + " " + s.title + " " + (s.repos || []).join(" ") + " " + (s.agent || "")).toLowerCase().indexOf(root.query) >= 0
    }
    // One copy of the items per change, shared by the list and the counts.
    readonly property var all: { stories.revision; return stories.items }
    readonly property var shown: ordered(root.all.filter(matches))
    function count(status) { return root.all.filter(s => s.status === status).length }
    function countPriority(p) { return root.all.filter(s => priorityOf(s) === p).length }
    function toggled(list, value) {
        const out = list.slice()
        const i = out.indexOf(value)
        if (i >= 0) out.splice(i, 1); else out.push(value)
        return out
    }
    function toggleStatus(status) { root.statusFilter = toggled(root.statusFilter, status) }
    function show(id) {
        if (id !== root.selected) {
            root.confirmStart = ""
            root.statusError = ""
            note.text = ""
            root.changedOnDisk = false
            root.picked = false
            root.priorityPick = ""
            root.priorityError = ""
        }
        root.selected = id
        reload()
    }
    // Reads the story again; says so when the file changed while shown.
    function reload() {
        if (root.selected === "") { root.story = ({}); return }
        const before = root.story.version
        const fresh = stories.detail(root.selected)
        const moved = before && fresh.version && before !== fresh.version && fresh.id === root.story.id
        if (moved)
            root.changedOnDisk = true
        // Someone else changed the status under a pick: the pick is void,
        // so one Enter can't overwrite what the user hasn't looked at.
        if (moved && root.picked && fresh.status !== root.story.status) {
            root.picked = false
            root.statusError = qsTr("%1 is now “%2” on disk: pick again.").arg(fresh.id).arg(fresh.status)
        }
        if (moved && root.priorityPick !== "" && fresh.priority !== root.story.priority && fresh.priority !== root.priorityPick) {
            root.priorityPick = ""
            root.priorityError = fresh.priority ? qsTr("%1 is now %2 on disk: pick again.").arg(fresh.id).arg(fresh.priority)
                                                : qsTr("%1's priority was removed on disk: pick again.").arg(fresh.id)
        }
        root.story = fresh
        if (root.picked && root.newStatus === fresh.status)
            root.picked = false
        if (root.priorityPick === fresh.priority)
            root.priorityPick = ""
        // An armed Start that can't go any more is disarmed.
        if (root.confirmStart !== "" && stories.cantStart(root.confirmStart) !== "")
            root.confirmStart = ""
        // The picker follows the story until the user picks something.
        // (-1 for a status that isn't one of the README's: shown as it is.)
        if (!root.picked)
            statusBox.currentIndex = stories.statuses.indexOf(fresh.status)
    }
    property bool picked: false
    // The priority the user picked to set ("" none yet), and why it failed.
    property string priorityPick: ""
    property string priorityError: ""
    function setPriority() {
        if (root.priorityPick === "" || root.story.version === undefined) return
        const p = root.priorityPick
        const why = stories.setPriority(root.story.id, p, root.story.version)
        root.changedOnDisk = false
        if (why === "") {
            backend.notice(qsTr("%1 is now %2").arg(root.story.id, p))
            root.priorityError = ""
            root.priorityPick = ""
            root.story = ({})
            reload()
        } else {
            root.priorityError = why
            reload()
        }
    }
    Connections {
        target: root.stories
        function onRevisionChanged() { if (root.opened) root.reload() }
    }
    readonly property string newStatus: statusBox.currentIndex >= 0 ? stories.statuses[statusBox.currentIndex] : ""
    readonly property bool needsNote: newStatus === "done" || newStatus === "blocked" || newStatus === "dropped"
    readonly property bool canSet: root.story.version !== undefined && newStatus !== "" && newStatus !== root.story.status
                                   && (!needsNote || note.text.trim() !== "")
    function setStatus() {
        if (!root.canSet) {
            if (root.newStatus !== "" && root.newStatus !== root.story.status && root.needsNote)
                root.statusError = root.newStatus === "done" ? qsTr("Give the evidence that it's live in production first.")
                                                             : qsTr("Say why in the note first.")
            return
        }
        const why = stories.setStatus(root.story.id, root.newStatus, note.text, root.story.version)
        root.changedOnDisk = false
        if (why === "") {
            backend.notice(qsTr("%1 is now %2").arg(root.story.id, root.newStatus))
            note.text = ""
            root.statusError = ""
            root.picked = false
            root.story = ({})  // shown anew, picker included
            reload()
        } else {
            root.statusError = why
            reload()
        }
    }

    // A priority as a small coloured chip ("" or "none": nothing; an
    // unknown value shown as it is, greyed, with a "?").
    component PriorityChip: Rectangle {
        property string value
        readonly property bool known: root.stories.priorities.indexOf(value) >= 0
        visible: value !== "" && value !== "none"
        implicitWidth: chipText.implicitWidth + 10
        implicitHeight: chipText.implicitHeight + 2
        radius: Math.min(4, theme.radius)
        color: Qt.alpha(root.priorityColor(known ? value : ""), value === "P0" ? 0.28 : 0.16)
        border.color: Qt.alpha(root.priorityColor(known ? value : ""), 0.55)
        Text {
            id: chipText
            anchors.centerIn: parent
            text: parent.known ? parent.value : "?" + parent.value
            color: root.priorityColor(parent.known ? parent.value : "")
            font.pixelSize: 11
            font.weight: Font.DemiBold
            textFormat: Text.PlainText
        }
    }

    contentItem: ColumnLayout {
        spacing: 10
        RowLayout {
            Layout.fillWidth: true
            Text {
                text: qsTr("Stories")
                color: theme.brightForeground
                font.pixelSize: 17
                font.weight: Font.DemiBold
            }
            Text {
                Layout.fillWidth: true
                text: root.stories.available ? qsTr("%1 of %n stories · %2", "", root.stories.items.length).arg(root.shown.length).arg(root.stories.folder)
                                             : root.stories.error
                color: root.stories.available || root.stories.folder === "" ? theme.muted : theme.red
                font.pixelSize: 12
                elide: Text.ElideMiddle
            }
            ChoiceButton {
                visible: root.stories.folderPicked && root.stories.available
                text: qsTr("Folder…")
                implicitHeight: 30
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Use another stories folder")
                onClicked: {
                    root.pickingFolder = !root.pickingFolder
                    root.folderError = ""
                    folderField.text = root.stories.folder
                    if (root.pickingFolder) folderField.forceActiveFocus()
                }
            }
            ChoiceButton {
                text: qsTr("Close")
                hint: "Esc"
                implicitHeight: 30
                onClicked: root.close()
            }
        }

        // Which folder (v0.12): none until one is picked; kept in
        // ~/.config/herdr-master/settings.json.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            visible: root.stories.folderPicked && (!root.stories.available || root.pickingFolder)
            spacing: 6
            Text {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: root.stories.folder === ""
                text: qsTr("Stories are speckit story files (S-*.md with a small front matter) in a folder of your project. Give that folder to see them here.")
                color: theme.muted
                font.pixelSize: 13
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                TextField {
                    id: folderField
                    Layout.fillWidth: true
                    placeholderText: qsTr("Stories folder, e.g. ~/code/myproject/stories")
                    onAccepted: if (text.trim() !== "") root.useFolder(text)
                }
                ChoiceButton {
                    primary: true
                    text: qsTr("Use this folder")
                    enabled: folderField.text.trim() !== ""
                    onClicked: root.useFolder(folderField.text)
                }
                ChoiceButton {
                    visible: root.stories.folder !== ""
                    text: qsTr("Turn off")
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Show no stories folder")
                    onClicked: root.useFolder("")
                }
            }
            Text {
                visible: root.folderError !== ""
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: root.folderError
                color: theme.red
                font.pixelSize: 12
            }
        }
        Text {
            Layout.fillWidth: true
            visible: root.stories.problems.length > 0
            text: qsTr("Not shown: %1").arg(root.stories.problems.join("; "))
            color: theme.red
            font.pixelSize: 12
            wrapMode: Text.Wrap
            maximumLineCount: 3
            elide: Text.ElideRight
        }

        RowLayout {
            // Nothing to list until a folder is picked.
            visible: root.stories.available || !root.stories.folderPicked
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 16

            // The list and its filters.
            ColumnLayout {
                Layout.fillWidth: false
                Layout.preferredWidth: Math.round(root.availableWidth * 0.44)
                Layout.maximumWidth: Math.round(root.availableWidth * 0.44)
                Layout.fillHeight: true
                spacing: 8
                TextField {
                    id: search
                    Layout.fillWidth: true
                    placeholderText: qsTr("Search: id, title, repo, agent")
                    Keys.onDownPressed: if (root.shown.length) {
                        list.currentIndex = 0
                        list.forceActiveFocus()
                        root.show(root.shown[0].id)
                    }
                    // Enter opens the first story shown.
                    Keys.onReturnPressed: if (root.shown.length) { list.currentIndex = 0; root.show(root.shown[0].id) }
                    Keys.onEnterPressed: if (root.shown.length) { list.currentIndex = 0; root.show(root.shown[0].id) }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: root.stories.statuses
                        delegate: ChoiceButton {
                            required property string modelData
                            text: modelData.replace(/-/g, "\u2011") + "\u00a0" + root.count(modelData)
                            selected: root.statusFilter.indexOf(modelData) >= 0
                            implicitHeight: 28
                            focusPolicy: Qt.NoFocus
                            onClicked: root.toggleStatus(modelData)
                        }
                    }
                }
                Flow {
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: root.stories.priorities.concat(["none"])
                        delegate: ChoiceButton {
                            required property string modelData
                            text: (modelData === "none" ? qsTr("no priority") : modelData).replace(/ /g, "\u00a0")
                                  + "\u00a0" + root.countPriority(modelData)
                            selected: root.priorityFilter.indexOf(modelData) >= 0
                            implicitHeight: 28
                            focusPolicy: Qt.NoFocus
                            onClicked: root.priorityFilter = root.toggled(root.priorityFilter, modelData)
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    ComboBox {
                        id: typeBox
                        Layout.preferredWidth: 170
                        model: [qsTr("All types")].concat(root.stories.types)
                        onActivated: index => root.typeFilter = index === 0 ? "" : root.stories.types[index - 1]
                        // A new list of types keeps the one picked (or drops it if it's gone).
                        onModelChanged: {
                            if (root.typeFilter !== "" && root.stories.types.indexOf(root.typeFilter) < 0)
                                root.typeFilter = ""
                            currentIndex = root.stories.types.indexOf(root.typeFilter) + 1
                        }
                    }
                    ComboBox {
                        id: sortBox
                        Layout.preferredWidth: 190
                        // [label, sortBy]
                        readonly property var choices: [[qsTr("Sort: priority"), "priority"], [qsTr("Sort: id"), "id"],
                                                        [qsTr("Sort: updated"), "updated"]]
                        model: choices.map(c => c[0])
                        currentIndex: choices.findIndex(c => c[1] === root.sortBy)
                        onActivated: index => root.sortBy = choices[index][1]
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Priority: P0 first, then the status, then the id. Id: newest first. Updated: last changed first.")
                    }
                    Item { Layout.fillWidth: true }
                    ChoiceButton {
                        visible: root.statusFilter.length > 0 || root.priorityFilter.length > 0 || root.typeFilter !== "" || search.text !== ""
                        text: qsTr("Clear filters")
                        implicitHeight: 28
                        onClicked: {
                            root.statusFilter = []
                            root.priorityFilter = []
                            root.typeFilter = ""
                            typeBox.currentIndex = 0
                            search.text = ""
                        }
                    }
                }
                ListView {
                    id: list
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: root.shown
                    spacing: 2
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}
                    // Only the user's own keys open a story; a new model (a poll,
                    // a chip) just puts the highlight back on the story shown.
                    keyNavigationEnabled: false
                    function step(by) {
                        const i = Math.max(0, Math.min(root.shown.length - 1, currentIndex + by))
                        if (i < 0 || i >= root.shown.length) return
                        currentIndex = i
                        root.show(root.shown[i].id)
                    }
                    Keys.onDownPressed: step(1)
                    Keys.onUpPressed: currentIndex <= 0 ? search.forceActiveFocus() : step(-1)
                    Keys.onReturnPressed: if (currentIndex >= 0 && currentIndex < root.shown.length) root.show(root.shown[currentIndex].id)
                    onModelChanged: {
                        currentIndex = root.shown.findIndex(s => s.id === root.selected)
                        if (currentIndex >= 0)
                            positionViewAtIndex(currentIndex, ListView.Contain)  // it may have moved (a new priority)
                    }
                    Text {
                        anchors.centerIn: parent
                        visible: list.count === 0 && root.stories.available
                        text: qsTr("No story matches.")
                        color: theme.muted
                        font.pixelSize: 13
                    }
                    delegate: Rectangle {
                        id: row
                        required property var modelData
                        required property int index
                        width: ListView.view.width - 10
                        implicitHeight: rowCol.implicitHeight + 12
                        radius: Math.min(6, theme.radius)
                        color: modelData.id === root.selected ? Qt.alpha(theme.accent, 0.16)
                               : rowHover.hovered ? Qt.alpha(theme.foreground, 0.06) : "transparent"
                        HoverHandler { id: rowHover }
                        TapHandler {
                            onTapped: {
                                list.currentIndex = row.index
                                root.show(row.modelData.id)
                            }
                        }
                        ColumnLayout {
                            id: rowCol
                            anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; margins: 8 }
                            spacing: 2
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                PriorityChip { value: row.modelData.priority || "" }
                                Text { text: row.modelData.id; color: theme.accent; font.pixelSize: 12; font.family: "monospace" }
                                Text {
                                    Layout.fillWidth: true
                                    text: row.modelData.title || ""
                                    color: theme.brightForeground
                                    font.pixelSize: 13
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8
                                Text { text: row.modelData.status; color: root.colorOf(row.modelData.status); font.pixelSize: 11; font.weight: Font.Medium }
                                Text { text: row.modelData.type; color: theme.muted; font.pixelSize: 11 }
                                Text {
                                    Layout.fillWidth: true
                                    text: (row.modelData.repos || []).join(", ")
                                    color: theme.muted
                                    font.pixelSize: 11
                                    elide: Text.ElideRight
                                    textFormat: Text.PlainText
                                }
                                Text {
                                    visible: row.modelData.agent !== "" || row.modelData.startingSince > 0
                                    text: row.modelData.agent !== "" ? "● " + row.modelData.agent : qsTr("starting…")
                                    color: row.modelData.agent !== "" ? theme.green : theme.muted
                                    font.pixelSize: 11
                                    textFormat: Text.PlainText
                                }
                            }
                        }
                    }
                }
            }

            Rectangle { Layout.fillHeight: true; implicitWidth: 1; color: Qt.alpha(theme.foreground, 0.12) }

            // One story.
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Text {
                    anchors.centerIn: parent
                    visible: root.selected === ""
                    text: qsTr("Pick a story on the left.")
                    color: theme.muted
                    font.pixelSize: 13
                }
                Text {
                    anchors { left: parent.left; right: parent.right; top: parent.top }
                    visible: root.selected !== "" && root.story.error !== undefined
                    text: root.story.error || ""
                    color: theme.red
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                Flickable {
                    anchors.fill: parent
                    visible: root.story.id !== undefined
                    clip: true
                    contentHeight: detail.implicitHeight + 20
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}
                    ColumnLayout {
                        id: detail
                        width: parent.width - 14
                        spacing: 8
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            PriorityChip {
                                Layout.alignment: Qt.AlignTop
                                Layout.topMargin: 3
                                value: root.story.priority || ""
                            }
                        Text {
                            Layout.fillWidth: true
                            text: root.story.title || ""
                            color: theme.brightForeground
                            font.pixelSize: 16
                            font.weight: Font.DemiBold
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                        }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: [root.story.id, root.story.type, root.story.status, (root.story.repos || []).join(", "),
                                   qsTr("created %1").arg(root.story.created || "?"), qsTr("updated %1").arg(root.story.updated || "?")]
                                  .filter(x => x).join("  ·  ")
                            color: theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: root.changedOnDisk
                            text: qsTr("This story changed on disk while shown; this is the new version.")
                            color: theme.accent
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }

                        // Who works on it, and Start.
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text {
                                Layout.fillWidth: true
                                text: root.story.agent ? qsTr("● %1 is working on it").arg(root.story.agent)
                                      : root.story.startingSince > 0 ? qsTr("Asked %1 to start an agent at %2; waiting for it.")
                                                                       .arg(backend.target).arg(new Date(root.story.startingSince).toLocaleTimeString(Qt.locale(), Locale.ShortFormat))
                                      : qsTr("No agent is working on it.")
                                color: root.story.agent ? theme.green : theme.muted
                                font.pixelSize: 13
                                wrapMode: Text.Wrap
                                textFormat: Text.PlainText
                            }
                            ChoiceButton {
                                visible: !!root.story.agent
                                text: qsTr("Open in herdr")
                                implicitHeight: 30
                                onClicked: backend.focusAgent(root.story.agent)
                            }
                            ChoiceButton {
                                readonly property string why: { root.stories.revision; return root.story.id ? root.stories.cantStart(root.story.id) : "" }
                                visible: !root.story.agent && !(root.story.startingSince > 0)
                                enabled: why === ""
                                primary: root.confirmStart === root.story.id
                                text: root.confirmStart === root.story.id ? qsTr("Ask %1 to start it").arg(backend.target) : qsTr("Start…")
                                implicitHeight: 30
                                ToolTip.visible: hovered
                                ToolTip.text: why !== "" ? why : qsTr("%1 names and starts an agent for this story; it goes in-progress once the agent is up.").arg(backend.target)
                                onClicked: {
                                    if (root.confirmStart !== root.story.id) {
                                        root.confirmStart = root.story.id
                                        return
                                    }
                                    root.confirmStart = ""
                                    backend.startStory(root.story.id)
                                }
                            }
                            ChoiceButton {
                                text: qsTr("Open file")
                                implicitHeight: 30
                                onClicked: backend.openLink(root.story.file, "file")
                            }
                        }

                        // Status.
                        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Qt.alpha(theme.foreground, 0.12) }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            Text { text: qsTr("Status"); color: theme.foreground; font.pixelSize: 13 }
                            ComboBox {
                                id: statusBox
                                Layout.preferredWidth: 150
                                model: root.stories.statuses
                                displayText: currentIndex < 0 ? qsTr("(%1)").arg(root.story.status || qsTr("no status")) : currentText
                                onActivated: {
                                    root.picked = true
                                    root.statusError = ""
                                }
                            }
                            TextField {
                                id: note
                                Layout.fillWidth: true
                                placeholderText: root.newStatus === "done" ? qsTr("Evidence it's live in production (required)")
                                                 : root.needsNote ? qsTr("Why (required)") : qsTr("Note for the log (optional)")
                                maximumLength: 1000
                                onTextEdited: root.statusError = ""
                                Keys.onReturnPressed: root.setStatus()
                                Keys.onEnterPressed: root.setStatus()
                            }
                            ChoiceButton {
                                Layout.minimumWidth: implicitWidth
                                text: qsTr("Set status")
                                primary: root.canSet
                                enabled: root.canSet
                                implicitHeight: 30
                                onClicked: root.setStatus()
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: root.newStatus === "done" && root.story.status !== "done"
                            text: qsTr("“done” means promoted to production; built and verified on staging is “on-staging”.")
                            color: theme.muted
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: root.statusError !== ""
                            text: root.statusError
                            color: theme.red
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                        }

                        // Priority: pick one, then Set priority (written like a status).
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            Text {
                                text: qsTr("Priority")
                                color: theme.foreground
                                font.pixelSize: 13
                                Layout.rightMargin: 4
                            }
                            Repeater {
                                model: root.stories.priorities
                                delegate: ChoiceButton {
                                    required property string modelData
                                    required property int index
                                    text: modelData
                                    selected: (root.priorityPick !== "" ? root.priorityPick : root.story.priority) === modelData
                                    implicitHeight: 30
                                    focusPolicy: Qt.NoFocus
                                    ToolTip.visible: hovered
                                    ToolTip.text: [qsTr("urgent"), qsTr("high"), qsTr("normal"), qsTr("low")][index]
                                    onClicked: {
                                        root.priorityError = ""
                                        // The picked one again, or the current one: no pick.
                                        root.priorityPick = (modelData === root.priorityPick || modelData === root.story.priority) ? "" : modelData
                                    }
                                }
                            }
                            Text {
                                Layout.fillWidth: true
                                text: root.stories.priorities.indexOf(root.story.priority) >= 0 ? ""
                                      : root.story.priority && root.story.priority !== "none" ? qsTr("now “%1”, not one of P0–P3").arg(root.story.priority)
                                      : qsTr("none yet")
                                color: theme.muted
                                font.pixelSize: 12
                                elide: Text.ElideRight
                                textFormat: Text.PlainText
                            }
                            ChoiceButton {
                                Layout.minimumWidth: implicitWidth
                                text: root.priorityPick !== "" ? qsTr("Set %1").arg(root.priorityPick) : qsTr("Set priority")
                                primary: root.priorityPick !== ""
                                enabled: root.priorityPick !== "" && root.story.version !== undefined
                                implicitHeight: 30
                                onClicked: root.setPriority()
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            visible: root.priorityError !== ""
                            text: root.priorityError
                            color: theme.red
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                        }

                        // Description and log.
                        Repeater {
                            model: [[qsTr("Context"), "context"], [qsTr("Done when"), "doneWhen"], [qsTr("Log"), "log"]]
                            delegate: ColumnLayout {
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 4
                                Text {
                                    text: modelData[0]
                                    color: theme.brightForeground
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                    Layout.topMargin: 6
                                }
                                Text {
                                    Layout.fillWidth: true
                                    readonly property string md: root.story[modelData[1]] || ""
                                    text: md !== "" ? backend.briefingHtml(md, theme.accent)
                                          : root.story[modelData[1]] === undefined ? qsTr("(the file has no “## %1” section)").arg(modelData[0])
                                          : qsTr("(empty)")
                                    textFormat: md !== "" ? Text.RichText : Text.PlainText
                                    color: md !== "" ? theme.foreground : theme.muted
                                    font.pixelSize: 13
                                    lineHeight: 1.15
                                    wrapMode: Text.Wrap
                                    onLinkActivated: link => backend.openHref(link)
                                    HoverHandler { cursorShape: parent.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
