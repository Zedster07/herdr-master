import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import "fitwords.js" as Fit

// A multi-choice option: the label wraps within the card instead of being
// cut off, with the box and the number beside its first line.
CheckBox {
    id: control
    property string hint: ""
    property bool cursor: false  // the keyboard's option (←/→, Space)
    Rectangle {
        visible: control.cursor
        anchors.fill: parent
        radius: Math.min(5, theme.radius)
        color: "transparent"
        border.width: 2
        border.color: theme.brightForeground
    }
    property string mark: ""
    property color labelColor: theme.foreground

    topPadding: 6
    bottomPadding: 6
    implicitHeight: Math.max(34, contentItem.implicitHeight + topPadding + bottomPadding)

    FontMetrics { id: metrics; font: control.font }
    // The box sits beside the first line, not between the lines.
    Binding {
        target: control.indicator
        property: "y"
        value: control.topPadding + (metrics.height - control.indicator.height) / 2
    }
    readonly property bool cut: control.availableWidth > 0 && labelText.text !== Fit.flat(text)
    ToolTip.visible: hovered && cut
    ToolTip.text: text

    contentItem: Row {
        readonly property real room: Math.max(20, control.availableWidth - control.indicator.width - control.spacing
                                              - (control.hint !== "" ? hintText.implicitWidth + spacing : 0)
                                              - (control.mark !== "" ? markText.implicitWidth + spacing : 0))
        // The box is on the left, or on the right in a right-to-left language.
        leftPadding: control.mirrored ? 0 : control.indicator.width + control.spacing
        rightPadding: control.mirrored ? control.indicator.width + control.spacing : 0
        spacing: 7
        Text {
            id: hintText
            visible: control.hint !== ""
            text: control.hint
            color: control.labelColor
            font: control.font
            height: metrics.height
            verticalAlignment: Text.AlignVCenter
        }
        Text {
            id: labelText
            width: Math.min(metrics.advanceWidth(Fit.flat(control.text)) + 1, parent.room)
            text: Fit.fitWords(control.text, metrics, parent.room)
            color: control.labelColor
            font: control.font
            wrapMode: Text.WordWrap
        }
        Text {
            id: markText
            visible: control.mark !== ""
            text: control.mark
            color: control.labelColor
            font: control.font
            height: metrics.height
            verticalAlignment: Text.AlignVCenter
        }
    }
}
