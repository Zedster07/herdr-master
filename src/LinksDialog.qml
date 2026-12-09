import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Links (v0.18): what runs on this laptop, what the tailnet sees, and the
// saved links (staging sites, dashboards), each with a live up/down dot
// (PROTOCOL.md section 25). Read-only toward the system: nothing here
// starts, stops, serves or opens a port; links open in the browser on a
// click only.
Popup {
    id: root
    readonly property var links: backend.activeLinks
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

    onOpened: { links.watching = true; flick.contentY = 0; confirmRemove = "" }
    onClosed: links.watching = false

    readonly property var tailnet: links.tailnet
    readonly property var self: tailnet.self || ({})
    // The saved link a first Remove click armed ("url\nlabel").
    property string confirmRemove: ""

    function dotColor(state) {
        return state === "up" ? theme.green : state === "down" ? theme.red : Qt.alpha(theme.foreground, 0.3)
    }
    function stateText(state, detail) {
        if (state === "up") return qsTr("up")
        if (state === "down") return detail ? qsTr("down: %1").arg(detail) : qsTr("down")
        return qsTr("checking…")
    }
    function scopeText(s) {
        switch (s.scope) {
        case "local": return qsTr("this laptop only")
        case "all": return qsTr("all networks")
        case "tailnet": return qsTr("tailnet only")
        case "lan": return qsTr("on %1").arg(s.addresses.join(", "))
        case "served": return qsTr("served by Tailscale")
        default: return ""
        }
    }
    function open_(url) { backend.openLink(url, "url") }
    readonly property var groups: {
        const by = {}, order = []
        for (const l of links.links) {
            const g = l.group || qsTr("Links")
            if (!by[g]) { by[g] = []; order.push(g) }
            by[g].push(l)
        }
        return order.map(g => ({ name: g, links: by[g] }))
    }

    component Dot: Rectangle {
        property string health: ""
        width: 10; height: 10; radius: 5
        color: root.dotColor(health)
        Layout.alignment: Qt.AlignVCenter
    }
    component Heading: Text {
        color: theme.brightForeground
        font.pixelSize: 16
        font.weight: Font.DemiBold
        topPadding: 6
    }
    component LinkText: Text {
        property string url: ""
        text: url
        textFormat: Text.PlainText
        color: theme.accent
        font.pixelSize: 13
        font.underline: hover.hovered
        elide: Text.ElideMiddle
        HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
        TapHandler { onTapped: root.open_(parent.url) }
        Accessible.role: Accessible.Link
        Accessible.name: url
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 12
            Text {
                text: qsTr("Links")
                color: theme.brightForeground
                font.pixelSize: 20
                font.weight: Font.DemiBold
            }
            Text {
                Layout.fillWidth: true
                text: root.links.refreshing ? qsTr("checking…")
                      : root.links.checkedAt !== "" ? qsTr("checked at %1; again every minute while this is open").arg(root.links.checkedAt) : ""
                color: theme.muted
                font.pixelSize: 13
                elide: Text.ElideRight
            }
            ChoiceButton {
                text: qsTr("Check now")
                enabled: !root.links.refreshing
                onClicked: root.links.refresh()
            }
            Button {
                text: qsTr("Close")
                flat: true
                font.capitalization: Font.MixedCase
                implicitHeight: 36
                onClicked: root.close()
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.links.problems.length > 0
            text: root.links.problems.join("\n")
            textFormat: Text.PlainText
            color: theme.yellow
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }

        Flickable {
            id: flick
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: width
            contentHeight: col.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            ColumnLayout {
                id: col
                width: flick.width - 12
                spacing: 8

                Heading { text: qsTr("Running on this laptop") }
                Text {
                    Layout.fillWidth: true
                    visible: root.links.services.length === 0
                    text: root.links.refreshing || root.links.checkedAt === "" ? qsTr("Looking…")
                          : root.links.problems.some(p => p.indexOf("(ss)") >= 0) ? qsTr("The listening ports couldn't be read (see above), so none are listed.")
                          : qsTr("No services found (system ports are left out).")
                    color: theme.muted
                    font.pixelSize: 13
                }
                Repeater {
                    model: root.links.services
                    delegate: Rectangle {
                        id: svc
                        required property var modelData
                        readonly property var s: modelData
                        // Open in a browser: a local URL that answered HTTP (or not checked yet).
                        // (Whether it speaks HTTP is only known while it's up.)
                        readonly property bool web: !s.tcpOnly && s.url !== "" && (s.http !== false || s.up !== "up")
                        Layout.fillWidth: true
                        implicitHeight: svcCol.implicitHeight + 16
                        radius: Math.min(8, theme.radius)
                        color: theme.surfaceDark
                        ColumnLayout {
                            id: svcCol
                            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 8; leftMargin: 12 }
                            spacing: 4
                            RowLayout {
                                spacing: 8
                                Dot { health: svc.s.scope === "served" ? (svc.s.servedUp || "") : svc.s.up }
                                Text {
                                    text: svc.s.name + (svc.s.project ? " · " + svc.s.project : "")
                                    textFormat: Text.PlainText
                                    color: theme.brightForeground
                                    font.pixelSize: 14
                                    font.weight: Font.DemiBold
                                }
                                Text {
                                    text: (svc.s.port > 0 ? ":" + svc.s.port + " · " : "") + root.scopeText(svc.s)
                                          + (svc.s.process ? " · " + svc.s.process : svc.s.otherUser ? " · " + qsTr("another user's (a container?)") : "")
                                    textFormat: Text.PlainText
                                    color: theme.muted
                                    font.pixelSize: 12
                                }
                                Text {
                                    visible: svc.s.scope !== "served"
                                    text: root.stateText(svc.s.up, svc.s.detail)
                                    color: svc.s.up === "down" ? theme.red : theme.muted
                                    font.pixelSize: 12
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                visible: svc.s.scope !== "served"
                                spacing: 8
                                Text { text: qsTr("Here:"); color: theme.muted; font.pixelSize: 12; Layout.preferredWidth: 70 }
                                LinkText { visible: svc.web; url: svc.s.url; Layout.fillWidth: true }
                                Text {
                                    visible: !svc.web
                                    Layout.fillWidth: true
                                    text: svc.s.url.replace("http://", "").replace(/\/$/, "") + " · " + qsTr("not a web page")
                                    textFormat: Text.PlainText
                                    color: theme.foreground
                                    font.pixelSize: 12
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                visible: svc.s.scope !== "served"
                                spacing: 8
                                Text { text: qsTr("Tailnet:"); color: theme.muted; font.pixelSize: 12; Layout.preferredWidth: 70 }
                                Dot { visible: !!svc.s.tailnetUrl; health: svc.s.tailnetUp || "" }
                                LinkText { visible: !!svc.s.tailnetUrl && svc.web; url: svc.s.tailnetUrl || ""; Layout.fillWidth: true }
                                Text {
                                    Layout.fillWidth: true
                                    visible: !svc.s.tailnetUrl || !svc.web
                                    text: svc.s.tailnetUrl ? svc.s.tailnetUrl.replace("http://", "").replace(/\/$/, "")
                                          : svc.s.servedUrl ? qsTr("only through Tailscale serve (below)")
                                          : root.self.dns ? qsTr("not reachable: it listens on %1 only").arg(svc.s.addresses.join(", "))
                                                          : qsTr("Tailscale isn't available")
                                    textFormat: Text.PlainText
                                    color: theme.muted
                                    font.pixelSize: 12
                                    wrapMode: Text.Wrap
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                visible: !!svc.s.servedUrl
                                spacing: 8
                                Text { text: qsTr("Served:"); color: theme.muted; font.pixelSize: 12; Layout.preferredWidth: 70 }
                                Dot { health: svc.s.servedUp || "" }
                                LinkText { url: svc.s.servedUrl || ""; Layout.fillWidth: true }
                                Text {
                                    visible: svc.s.servedUp === "down"
                                    text: svc.s.servedDetail || qsTr("down")
                                    textFormat: Text.PlainText
                                    color: theme.red
                                    font.pixelSize: 12
                                }
                            }
                        }
                    }
                }
                Text {
                    Layout.fillWidth: true
                    text: qsTr("A tailnet link is the one to open from the phone. Its dot says this laptop reached the port on its tailnet address; a firewall could still stop other devices.")
                    color: theme.muted
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }

                Heading { text: qsTr("Tailnet") }
                Text {
                    Layout.fillWidth: true
                    visible: !root.tailnet.ok || (root.tailnet.error || "") !== ""
                    text: root.tailnet.error || qsTr("Tailscale status can't be read.")
                    textFormat: Text.PlainText
                    color: theme.yellow
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                Repeater {
                    model: root.tailnet.ok ? [Object.assign({ me: true }, root.self, { ip: (root.self.ips || [])[0] || "" })].concat(root.tailnet.peers || []) : []
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 8
                        Dot { health: modelData.online ? "up" : "down" }
                        Text {
                            text: modelData.name + (modelData.me ? " " + qsTr("(this laptop)") : "")
                            textFormat: Text.PlainText
                            color: theme.brightForeground
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }
                        Text {
                            Layout.fillWidth: true
                            text: [modelData.os, modelData.ip, modelData.dns,
                                   modelData.online ? qsTr("online") : modelData.lastSeen ? qsTr("offline, last seen %1").arg(new Date(Date.parse(modelData.lastSeen)).toLocaleString(Qt.locale(), "d MMM HH:mm")) : qsTr("offline")]
                                  .filter(x => x).join(" · ")
                            textFormat: Text.PlainText
                            color: theme.muted
                            font.pixelSize: 12
                            elide: Text.ElideRight
                        }
                    }
                }

                Heading { text: qsTr("Saved links") }
                Text {
                    Layout.fillWidth: true
                    visible: root.links.links.length === 0
                    text: qsTr("None yet. Add one below; master and the agents can add them to %1 too.").arg(root.links.registry)
                    textFormat: Text.PlainText
                    color: theme.muted
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                Repeater {
                    model: root.groups
                    delegate: ColumnLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 4
                        Text {
                            text: modelData.name
                            textFormat: Text.PlainText
                            color: theme.foreground
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                        }
                        Repeater {
                            model: modelData.links
                            delegate: RowLayout {
                                id: saved
                                required property var modelData
                                readonly property string armKey: modelData.url + "\n" + modelData.label
                                Layout.fillWidth: true
                                spacing: 8
                                Dot { health: saved.modelData.up }
                                Text {
                                    text: saved.modelData.label
                                    textFormat: Text.PlainText
                                    color: theme.accent
                                    font.pixelSize: 13
                                    font.underline: savedHover.hovered
                                    HoverHandler { id: savedHover; cursorShape: Qt.PointingHandCursor }
                                    TapHandler { onTapped: root.open_(saved.modelData.url) }
                                    Accessible.role: Accessible.Link
                                    Accessible.name: saved.modelData.label
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: [saved.modelData.url, saved.modelData.note,
                                           saved.modelData.up === "down" ? root.stateText("down", saved.modelData.detail) : ""].filter(x => x).join(" · ")
                                    textFormat: Text.PlainText
                                    color: saved.modelData.up === "down" ? theme.red : theme.muted
                                    font.pixelSize: 12
                                    elide: Text.ElideRight
                                }
                                ChoiceButton {
                                    text: root.confirmRemove === saved.armKey ? qsTr("Remove it?") : qsTr("Remove")
                                    Accessible.name: root.confirmRemove === saved.armKey ? qsTr("Confirm removing %1").arg(saved.modelData.label)
                                                                                         : qsTr("Remove %1").arg(saved.modelData.label)
                                    onClicked: {
                                        if (root.confirmRemove !== saved.armKey) { root.confirmRemove = saved.armKey; return }
                                        root.confirmRemove = ""
                                        if (!root.links.removeLink(saved.modelData.url, saved.modelData.label))
                                            win.toast(root.links.lastError())
                                    }
                                }
                            }
                        }
                    }
                }

                // Add a link.
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    NoteField { id: addLabel; Layout.preferredWidth: 160; placeholderText: qsTr("Name"); Accessible.name: qsTr("Link name") }
                    NoteField { id: addUrl; Layout.fillWidth: true; placeholderText: qsTr("https://…"); Accessible.name: qsTr("Link address") }
                    NoteField { id: addGroup; Layout.preferredWidth: 120; placeholderText: qsTr("Group (optional)"); Accessible.name: qsTr("Link group") }
                    NoteField { id: addNote; Layout.preferredWidth: 180; placeholderText: qsTr("Note (optional)"); Accessible.name: qsTr("Link note") }
                    ChoiceButton {
                        primary: true
                        text: qsTr("Add")
                        enabled: addLabel.text.trim() !== "" && addUrl.text.trim() !== ""
                        onClicked: {
                            if (root.links.addLink(addLabel.text, addUrl.text, addGroup.text, addNote.text)) {
                                addLabel.text = ""; addUrl.text = ""; addNote.text = ""
                                addError.text = ""
                            } else {
                                addError.text = root.links.lastError()
                            }
                        }
                    }
                }
                Text {
                    id: addError
                    Layout.fillWidth: true
                    visible: text !== ""
                    textFormat: Text.PlainText
                    color: theme.red
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
