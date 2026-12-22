import QtQuick
import QtQuick.Templates as T
import "fitwords.js" as Fit

// A compact button drawn from the theme: filled with the accent when it is
// the primary (recommended) choice, a quiet tint otherwise. Never wider than
// maxWidth: a longer label wraps onto more lines and the button grows in
// height, with the number and the mark staying beside the first line.
T.Button {
    id: control
    property bool primary: false      // a filled action button (Submit, Send)
    property bool selected: false     // a picked option
    property bool recommended: false  // master's recommendation, outlined
    property string hint: ""   // a small number or key shown before the label
    property string mark: ""   // shown after the label, e.g. ★
    property bool cursor: false  // the keyboard's option (←/→, Space)
    property real maxWidth: Infinity
    readonly property real labelHeight: label.implicitHeight
    // True when a word had to be cut short ("…"): show the label on hover.
    readonly property bool cut: label.text !== Fit.flat(text)

    readonly property real padH: 11
    readonly property real chrome: 2 * padH + (hint !== "" ? hintText.implicitWidth + row.spacing : 0)
                                   + (mark !== "" ? markText.implicitWidth + row.spacing : 0)
    // The widest the label itself may be.
    // Before layout maxWidth can be 0: treat that as no limit yet.
    readonly property real limit: maxWidth > 0 ? maxWidth : Infinity
    readonly property real labelRoom: Math.max(Math.min(20, limit), limit - chrome)

    implicitWidth: Math.min(row.naturalWidth + 2 * padH, limit)
    implicitHeight: Math.max(32, label.implicitHeight + 14)
    focusPolicy: Qt.NoFocus
    hoverEnabled: true
    opacity: enabled ? 1 : 0.45

    readonly property bool filled: (primary && enabled) || selected
    readonly property color textColor: filled ? theme.accentForeground : recommended ? theme.accent : theme.foreground

    background: Rectangle {
        radius: Math.min(5, theme.radius)
        color: control.filled ? (control.down ? Qt.darker(theme.accent, 1.15) : control.hovered ? Qt.lighter(theme.accent, 1.08) : theme.accent)
                              : (control.down ? Qt.alpha(theme.foreground, 0.16) : control.hovered ? Qt.alpha(theme.foreground, 0.11) : Qt.alpha(theme.foreground, 0.06))
        border.width: control.filled ? 0 : control.recommended ? 1.5 : 1
        border.color: control.recommended ? theme.accent : Qt.alpha(theme.foreground, 0.08)
        Rectangle {
            visible: control.cursor
            anchors.fill: parent
            anchors.margins: -3
            radius: parent.radius + 2
            color: "transparent"
            border.width: 2
            border.color: theme.brightForeground
        }
    }
    FontMetrics { id: metrics; font: label.font }
    // A property, so it follows the weight when the button becomes filled
    // (a call to metrics.advanceWidth() doesn't run again, and the label wraps).
    TextMetrics { id: oneLine; font: label.font; text: Fit.flat(control.text) }
    contentItem: Item {
        clip: true  // only if it can't fit at all
        implicitWidth: row.naturalWidth
        implicitHeight: label.implicitHeight
        Row {
            id: row
            // The width everything would take on one line.
            readonly property real naturalWidth: (control.hint !== "" ? hintText.implicitWidth + spacing : 0)
                                                 + oneLine.advanceWidth
                                                 + (control.mark !== "" ? markText.implicitWidth + spacing : 0)
            anchors.centerIn: parent
            spacing: 7
            Text {
                id: hintText
                visible: control.hint !== ""
                text: control.hint
                color: control.filled ? theme.accentForeground : theme.muted
                opacity: control.filled ? 0.65 : 1
                font.pixelSize: 11
                font.weight: Font.Bold
                // As tall as the label's first line, so it sits beside it.
                height: metrics.height
                verticalAlignment: Text.AlignVCenter
            }
            Text {
                id: label
                width: Math.min(oneLine.advanceWidth + 1, control.labelRoom)
                text: Fit.fitWords(control.text, metrics, control.labelRoom)
                color: control.textColor
                font.pixelSize: 13
                font.weight: control.filled || control.recommended ? Font.DemiBold : Font.Normal
                wrapMode: Text.WordWrap
            }
            Text {
                id: markText
                visible: control.mark !== ""
                text: control.mark
                color: control.textColor
                font.pixelSize: 13
                height: metrics.height
                verticalAlignment: Text.AlignVCenter
            }
        }
    }
}
