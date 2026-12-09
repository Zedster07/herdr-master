import QtQuick
import QtQuick.Layouts

// A small uppercase heading with a count, for the side panel's sections.
RowLayout {
    property alias text: title.text
    property int count: 0
    Layout.fillWidth: true
    spacing: 6
    Text {
        id: title
        color: theme.muted
        font.pixelSize: 11
        font.weight: Font.DemiBold
        font.capitalization: Font.AllUppercase
        font.letterSpacing: 0.6
    }
    Text {
        visible: parent.count > 0
        text: parent.count
        color: theme.muted
        font.pixelSize: 11
    }
    Item { Layout.fillWidth: true }
}
