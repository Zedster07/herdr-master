import QtQuick
import QtQuick.Templates as T

// A single-line text box with an inline placeholder (Material's floating
// label is too tall for a card).
T.TextField {
    id: control
    implicitWidth: 200
    implicitHeight: 34
    leftPadding: 10
    rightPadding: 10
    verticalAlignment: TextInput.AlignVCenter
    color: theme.brightForeground
    selectionColor: theme.accent
    selectedTextColor: theme.accentForeground
    placeholderTextColor: theme.muted
    font.pixelSize: 13
    selectByMouse: true

    Text {
        x: control.leftPadding
        anchors.verticalCenter: parent.verticalCenter
        width: control.width - control.leftPadding - control.rightPadding
        visible: control.text === "" && control.preeditText === ""
        text: control.placeholderText
        color: control.placeholderTextColor
        font: control.font
        elide: Text.ElideRight
    }

    background: Rectangle {
        radius: Math.min(5, theme.radius)
        color: Qt.alpha(theme.foreground, 0.04)
        border.width: control.activeFocus ? 2 : 1
        border.color: control.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.12)
    }
}
