import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// Phone access over Tailscale (v0.10): on/off, where it's reachable or why
// not, pairing a phone with a QR code, the paired phones, and the opt-ins.
Popup {
    id: root
    readonly property var phone: backend.phone
    anchors.centerIn: parent
    width: Math.min(620, win.width - 40)
    height: Math.min(implicitHeight, win.height - 40)
    modal: true
    focus: true
    // A stray click outside mustn't cancel an open pairing.
    closePolicy: Popup.CloseOnEscape
    padding: 20
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.surface
        radius: Math.min(10, theme.radius)
        border.color: Qt.alpha(theme.foreground, 0.15)
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    onOpened: if (phone.enabled) phone.checkNow()
    onClosed: {
        phone.cancelPair()
        root.confirm = ""
    }

    // Revoke / Forget all ask once more on the same button: "" or an id or "all".
    property string confirm: ""
    property real now: Date.now()
    Timer {
        interval: 1000
        repeat: true
        triggeredOnStart: true
        running: root.opened && root.phone.pairCode !== ""
        onTriggered: root.now = Date.now()
    }
    // When a pairing ends, its space is kept a few seconds, so the switches
    // below don't jump under the pointer (they'd get the next click).
    property bool pairing: phone.pairCode !== ""
    onPairingChanged: if (!pairing) holdSpace.restart()
    Timer { id: holdSpace; interval: 6000 }
    function when(ms) { return ms > 0 ? new Date(ms).toLocaleString(Qt.locale(), Locale.ShortFormat) : "" }

    // A switch that follows the backend, which may refuse or say why.
    component Toggle: Switch {
        id: toggle
        property bool value
        signal picked(bool on)
        checked: value
        onToggled: {
            picked(checked)
            checked = Qt.binding(() => toggle.value)
        }
    }

    contentItem: Flickable {
        clip: true
        contentHeight: col.implicitHeight
        implicitHeight: col.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}

        ColumnLayout {
            id: col
            width: parent.width
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Phone access")
                    color: theme.brightForeground
                    font.pixelSize: 17
                    font.weight: Font.DemiBold
                }
                Toggle {
                    // Off always works, also in a build without the server.
                    enabled: root.phone.available || root.phone.enabled
                    value: root.phone.enabled
                    onPicked: on => root.phone.enabled = on
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Serve the phone page on 127.0.0.1 for tailscale serve, while this app runs")
                }
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("Answer your cards from the phone, over your tailnet only. Nothing is reachable from the internet, and the phone can't run commands, see terminals, or start or close agents.")
                color: theme.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            Text {
                Layout.fillWidth: true
                text: root.phone.status
                color: root.phone.reachable ? theme.green : (root.phone.enabled ? theme.red : theme.muted)
                font.pixelSize: 13
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
            }
            // Logged out: the serve command can't work yet, so say what comes first.
            Text {
                Layout.fillWidth: true
                visible: root.phone.needsLogin
                text: qsTr("1. Run sudo tailscale up first (Tailscale is logged out here), and log in on the phone too.\n2. Then, once: %1").arg(root.phone.serveCommand)
                color: theme.foreground
                font.pixelSize: 13
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
            }
            RowLayout {
                Layout.fillWidth: true
                visible: root.phone.enabled && !root.phone.reachable && root.phone.available
                ChoiceButton {
                    visible: root.phone.needsLogin
                    text: qsTr("Copy sudo tailscale up")
                    implicitHeight: 30
                    onClicked: {
                        backend.copyText("sudo tailscale up")
                        backend.notice(qsTr("Copied: %1").arg("sudo tailscale up"))
                    }
                }
                ChoiceButton {
                    text: root.phone.needsLogin ? qsTr("Copy the serve command (after logging in)") : qsTr("Copy the serve command")
                    implicitHeight: 30
                    onClicked: {
                        backend.copyText(root.phone.serveCommand)
                        backend.notice(qsTr("Copied: %1").arg(root.phone.serveCommand))
                    }
                }
                ChoiceButton {
                    text: qsTr("Check again")
                    implicitHeight: 30
                    onClicked: root.phone.checkNow()
                }
            }

            // Pairing
            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Qt.alpha(theme.foreground, 0.12) }
            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Paired phones")
                    color: theme.brightForeground
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                }
                ChoiceButton {
                    text: root.phone.pairCode !== "" ? qsTr("Cancel pairing") : qsTr("Pair a phone")
                    primary: root.phone.pairCode === ""
                    implicitHeight: 30
                    enabled: root.phone.reachable || root.phone.pairCode !== ""
                    onClicked: root.phone.pairCode !== "" ? root.phone.cancelPair() : root.phone.pair()
                }
            }
            Text {
                Layout.fillWidth: true
                visible: root.phone.pairError !== ""
                text: root.phone.pairError
                color: theme.red
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            ColumnLayout {
                Layout.fillWidth: true
                visible: root.pairing || holdSpace.running
                Layout.minimumHeight: visible && !root.pairing ? 300 : 0
                Text {
                    Layout.fillWidth: true
                    visible: !root.pairing
                    text: qsTr("Pairing closed. The paired phones are listed below.")
                    color: theme.green
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                spacing: 6
                Text {
                    Layout.fillWidth: true
                    visible: root.pairing
                    text: qsTr("Scan with the phone's camera (Tailscale on, signed in as you). Works once, for %n seconds.", "",
                               Math.max(0, Math.round((root.phone.pairExpires - root.now) / 1000)))
                    color: theme.foreground
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                Image {
                    Layout.alignment: Qt.AlignHCenter
                    visible: root.phone.pairQr !== ""
                    source: root.phone.pairQr
                    sourceSize.width: 240
                    sourceSize.height: 240
                    width: 240
                    height: 240
                    smooth: false
                    fillMode: Image.PreserveAspectFit
                }
                TextEdit {
                    Layout.fillWidth: true
                    text: root.phone.pairUrl
                    readOnly: true
                    selectByMouse: true
                    color: theme.muted
                    font.family: "monospace"
                    font.pixelSize: 11
                    wrapMode: TextEdit.WrapAnywhere
                }
            }
            Text {
                Layout.fillWidth: true
                visible: root.phone.devices.length === 0
                text: qsTr("No phone is paired.")
                color: theme.muted
                font.pixelSize: 12
            }
            Repeater {
                model: root.phone.devices
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        Layout.fillWidth: true
                        text: qsTr("%1 · paired %2 · last used %3%4").arg(modelData.name).arg(root.when(modelData.paired))
                              .arg(root.when(modelData.lastUsed)).arg(modelData.expired ? qsTr(" · expired") : "")
                        color: modelData.expired ? theme.muted : theme.foreground
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }
                    ChoiceButton {
                        text: root.confirm === modelData.id ? qsTr("Revoke it") : qsTr("Revoke")
                        implicitHeight: 28
                        onClicked: {
                            if (root.confirm !== modelData.id) {
                                root.confirm = modelData.id
                                return
                            }
                            root.confirm = ""
                            root.phone.revoke(modelData.id)
                        }
                    }
                }
            }
            ChoiceButton {
                visible: root.phone.devices.length > 1
                text: root.confirm === "all" ? qsTr("Forget every phone") : qsTr("Forget all")
                implicitHeight: 28
                onClicked: {
                    if (root.confirm !== "all") {
                        root.confirm = "all"
                        return
                    }
                    root.confirm = ""
                    root.phone.forgetAll()
                }
            }

            // Opt-ins
            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Qt.alpha(theme.foreground, 0.12) }
            Text {
                Layout.fillWidth: true
                text: qsTr("What the phone may do besides answering questions")
                color: theme.brightForeground
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }
            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: qsTr("See %1's last reply").arg(backend.target)
                    color: theme.foreground
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                Toggle { value: root.phone.showReply; onPicked: on => root.phone.showReply = on }
            }
            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Send %1 free-text messages (it acts on them)").arg(backend.target)
                    color: theme.foreground
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                Toggle { value: root.phone.freeText; onPicked: on => root.phone.freeText = on }
            }
            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Approve / Deny permission prompts, after a confirm screen that shows the whole command")
                    color: theme.foreground
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                Toggle { value: root.phone.approve; onPicked: on => root.phone.approve = on }
            }
            RowLayout {
                Layout.fillWidth: true
                Text {
                    Layout.fillWidth: true
                    text: qsTr("Approve / Decline Tech requests and triage Scout opportunities, after a confirm screen")
                    color: theme.foreground
                    font.pixelSize: 13
                    wrapMode: Text.Wrap
                }
                Toggle { value: root.phone.decide; onPicked: on => root.phone.decide = on }
            }
            Text {
                Layout.fillWidth: true
                text: qsTr("Allowed Tailscale login: %1").arg(root.phone.logins.length ? root.phone.logins.join(", ") : qsTr("none yet (log in to Tailscale)"))
                color: theme.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            ChoiceButton {
                Layout.alignment: Qt.AlignRight
                text: qsTr("Close")
                hint: "Esc"
                onClicked: root.close()
            }
        }
    }
}
