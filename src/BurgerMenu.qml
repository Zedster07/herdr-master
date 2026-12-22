import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The header's one menu (v0.21): every view and action that used to sit in
// the header, with the same badges on its rows. Arrows, Enter and Esc work
// as in any menu; the shortcuts (Ctrl+D, Ctrl+S, …) still work without it.
Menu {
    id: menu
    width: 320
    padding: 6
    Material.roundedScale: theme.radius
    background: Rectangle {
        implicitWidth: menu.width
        color: theme.surface
        radius: Math.min(10, theme.radius)
        border.color: Qt.alpha(theme.foreground, 0.15)
    }

    // Opens a view after the menu has closed (it gives the focus back first).
    function later(fn) { Qt.callLater(fn) }

    component Entry: MenuItem {
        id: entry
        // Hidden rows take no room and no keyboard stop.
        property bool shown: true
        property string keys: ""
        property string hint: ""
        property string badge: ""
        property color badgeColor: theme.accent
        property color badgeTextColor: theme.accentForeground
        property bool dot: false
        property color dotColor: theme.accent
        visible: shown
        enabled: shown
        height: shown ? implicitHeight : 0
        implicitHeight: hint !== "" ? 48 : 34
        leftPadding: 10
        rightPadding: 10
        Accessible.name: text + (badge !== "" ? ", " + badge : "") + (hint !== "" ? ", " + hint : "")
        contentItem: RowLayout {
            spacing: 8
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 1
                Text {
                    Layout.fillWidth: true
                    text: entry.text
                    color: entry.enabled ? theme.foreground : theme.muted
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }
                Text {
                    Layout.fillWidth: true
                    visible: entry.hint !== ""
                    text: entry.hint
                    color: theme.muted
                    font.pixelSize: 11
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                }
            }
            Rectangle {
                visible: entry.dot
                Layout.alignment: Qt.AlignVCenter
                width: 8; height: 8; radius: 4
                color: entry.dotColor
            }
            Rectangle {
                visible: entry.badge !== ""
                Layout.alignment: Qt.AlignVCenter
                implicitWidth: Math.max(18, badgeLabel.implicitWidth + 10)
                implicitHeight: 18
                radius: 9
                color: entry.badgeColor
                Text {
                    id: badgeLabel
                    anchors.centerIn: parent
                    text: entry.badge
                    color: entry.badgeTextColor
                    font.pixelSize: 11
                    font.weight: Font.Bold
                }
            }
            Text {
                visible: entry.keys !== ""
                Layout.alignment: Qt.AlignVCenter
                text: entry.keys
                color: theme.muted
                font.pixelSize: 11
            }
        }
        background: Rectangle {
            radius: Math.min(6, theme.radius)
            color: entry.highlighted ? Qt.alpha(theme.accent, 0.16) : "transparent"
        }
    }

    Entry {
        text: qsTr("Decisions")
        keys: "Ctrl+D"
        badge: backend.decisions.count > 0 ? String(backend.decisions.count) : ""
        badgeColor: backend.decisions.blockerCount > 0 ? theme.red : theme.accent
        badgeTextColor: backend.decisions.blockerCount > 0 ? theme.brightForeground : theme.accentForeground
        onTriggered: menu.later(() => decisionsDialog.open())
    }
    Entry {
        text: qsTr("Stories")
        keys: "Ctrl+S"
        onTriggered: menu.later(() => storiesDialog.open())
    }
    Entry {
        shown: backend.team.available
        text: qsTr("Team")
        keys: "Ctrl+T"
        onTriggered: menu.later(() => teamDialog.open())
    }
    Entry {
        shown: backend.tech.available
        text: qsTr("Tech")
        keys: "Ctrl+E"
        // A count, or "!" when request files couldn't be read.
        badge: backend.tech.proposedCount > 0 ? String(backend.tech.proposedCount) : (backend.tech.problems.length > 0 ? "!" : "")
        badgeColor: backend.tech.proposedCount === 0 && backend.tech.problems.length > 0 ? theme.red : theme.accent
        onTriggered: menu.later(() => techDialog.open())
    }
    Entry {
        shown: backend.scout.available
        text: qsTr("Scout")
        keys: "Ctrl+O"
        badge: backend.scout.unreadCount > 0 ? String(backend.scout.unreadCount) : (backend.scout.problems.length > 0 ? "!" : "")
        badgeColor: backend.scout.unreadCount === 0 && backend.scout.problems.length > 0 ? theme.red : theme.accent
        onTriggered: menu.later(() => scoutDialog.open())
    }
    Entry {
        text: qsTr("Links")
        keys: "Ctrl+I"
        onTriggered: menu.later(() => linksDialog.open())
    }
    Entry {
        text: qsTr("New agent")
        keys: "Ctrl+N"
        onTriggered: menu.later(() => newAgentDialog.open())
    }
    MenuSeparator {}
    Entry {
        text: qsTr("Phone access")
        hint: backend.phone.enabled ? backend.phone.status : qsTr("Off")
        dot: backend.phone.enabled
        dotColor: backend.phone.reachable ? theme.green : theme.red
        onTriggered: menu.later(() => phoneDialog.open())
    }
    Entry {
        shown: backend.hqAvailable
        text: qsTr("HQ plugin")
        hint: backend.hq.state === "off" ? qsTr("Off") : backend.hq.state === "online" ? qsTr("Online")
              : backend.hq.state === "offline" ? qsTr("Offline") : qsTr("Token refused")
        dot: backend.hq.state !== "off"
        dotColor: backend.hq.state === "online" ? theme.green : backend.hq.state === "refused" ? theme.red : theme.muted
        onTriggered: menu.later(() => hqDialog.open())
    }
    Entry {
        shown: backend.notificationsAvailable
        text: backend.notifications ? qsTr("Desktop notifications: on") : qsTr("Desktop notifications: off")
        hint: backend.notifications ? qsTr("Pick to turn them off") : qsTr("Pick to turn them on")
        onTriggered: backend.notifications = !backend.notifications
    }
    Entry {
        text: qsTr("This PC's weekly share")
        keys: "Ctrl+U"
        hint: backend.weekly.label
        onTriggered: menu.later(() => usageDialog.open())
    }
    MenuSeparator {}
    Entry {
        shown: backend.releases.enabled
        text: qsTr("Look for updates")
        hint: backend.releases.updateState === "installed" ? qsTr("Installed: restart to use it")
              : backend.releases.message !== "" ? backend.releases.message : qsTr("This is %1").arg(backend.releases.current)
        dot: backend.releases.available || backend.releases.updateState === "installed"
        onTriggered: menu.later(() => { updatesDialog.open(); backend.releases.check() })
    }
    Entry {
        shown: backend.releases.enabled
        enabled: shown && (backend.releases.available || backend.releases.updateState === "installed")
        text: backend.releases.updateState === "installed" ? qsTr("Restart to finish the update")
              : backend.releases.available ? qsTr("Update to %1").arg(backend.releases.latest) : qsTr("Update")
        hint: backend.releases.available || backend.releases.updateState === "installed" ? ""
              : qsTr("Nothing to install: look for updates first")
        dot: backend.releases.available || backend.releases.updateState === "installed"
        onTriggered: menu.later(() => {
            updatesDialog.open()
            if (backend.releases.updateState === "installed")
                backend.releases.restart()
            else
                updatesDialog.error = backend.releases.update()
        })
    }
    Entry {
        text: qsTr("Keyboard shortcuts")
        keys: "?"
        onTriggered: menu.later(() => win.helpVisible = true)
    }
}
