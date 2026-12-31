// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A line of a form: its name, and what it has at the right.
Item {
    id: field
    property string text
    property string note
    default property alias content: end.data
    width: parent?.width ?? 0
    height: Math.max(Theme.px(34), words.height + 8)
    Column {
        id: words
        anchors { left: parent.left; right: end.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
        spacing: 1
        Text { width: parent.width; wrapMode: Text.Wrap; text: field.text; textFormat: Text.PlainText; color: Theme.text; font.pixelSize: Theme.px(13) }
        Text { visible: text !== ""; width: parent.width; wrapMode: Text.Wrap; text: field.note; textFormat: Text.PlainText; color: Theme.dim; font.pixelSize: Theme.px(11) }
    }
    Row { id: end; spacing: 6; anchors { right: parent.right; verticalCenter: parent.verticalCenter } }
}
