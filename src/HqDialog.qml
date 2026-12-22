import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// HQ plugin settings: one checkbox and the
// URL. Off by default. The token is never shown or typed here: it is read
// from ~/.config/herdr-master/hq-token when the plugin is turned on.
Popup {
    id: root
    readonly property var hq: backend.hq
    anchors.centerIn: parent
    width: Math.min(520, win.width - 40)
    modal: true
    focus: true
    padding: 20
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.surface
        radius: Math.min(10, theme.radius)
        border.color: Qt.alpha(theme.foreground, 0.15)
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    onOpened: urlField.text = hq.url !== "" ? hq.url : "http://127.0.0.1:7171"

    function stateText() {
        switch (hq.state) {
        case "online": return qsTr("Online")
        case "offline": return qsTr("Offline") + (hq.lastError !== "" ? ": " + hq.lastError : "")
        case "refused": return qsTr("Token refused") + ": " + hq.lastError
        default: return hq.lastError !== "" ? qsTr("Off") + ": " + hq.lastError : qsTr("Off")
        }
    }

    contentItem: ColumnLayout {
        spacing: 10
        Text {
            text: qsTr("Company HQ")
            color: theme.brightForeground
            font.pixelSize: 17
            font.weight: Font.DemiBold
        }
        CheckBox {
            id: box
            Layout.fillWidth: true
            text: qsTr("HQ plugin")
            checked: root.hq.wanted
            onToggled: {
                backend.setHq(checked, urlField.text)
                checked = Qt.binding(() => root.hq.wanted)
            }
        }
        Text {
            Layout.fillWidth: true
            text: qsTr("Your answers and card events are also sent to HQ on this PC, after master has them. Turning it off, or HQ being down, changes nothing else.")
            color: theme.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        TextField {
            id: urlField
            Layout.fillWidth: true
            placeholderText: "http://127.0.0.1:7171"
            selectByMouse: true
            onEditingFinished: if (root.hq.wanted && text !== root.hq.url) backend.setHq(true, text)
        }
        Text {
            Layout.fillWidth: true
            text: root.stateText()
            color: root.hq.state === "refused" ? theme.red : (root.hq.state === "online" ? theme.green : theme.muted)
            font.pixelSize: 13
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }
        Button {
            visible: root.hq.wanted && root.hq.state !== "online"
            text: qsTr("Try again (reads the token file again)")
            onClicked: backend.setHq(true, urlField.text)
        }
        Button {
            text: qsTr("Close")
            Layout.alignment: Qt.AlignRight
            onClicked: root.close()
        }
    }
}
