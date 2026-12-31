// SPDX-License-Identifier: GPL-3.0-or-later
import QtCore
import QtQuick
import QtQuick.Dialogs

// A folder, and how to choose another.
Rectangle {
    id: place
    required property var archive
    property string path
    property string title
    readonly property string home: archive.local(StandardPaths.writableLocation(StandardPaths.HomeLocation))
    width: parent?.width ?? 0
    height: Theme.px(44)
    radius: 12
    color: Theme.field
    border.color: Theme.line
    Glyph { x: 12; anchors.verticalCenter: parent.verticalCenter; size: Theme.px(18); name: "folder"; color: Theme.accent }
    Text { x: 20 + Theme.px(18); width: parent.width - x - pick.width - 16; anchors.verticalCenter: parent.verticalCenter; elide: Text.ElideMiddle; text: (place.path + "/").startsWith(place.home + "/") ? "~" + place.path.slice(place.home.length) : place.path; textFormat: Text.PlainText; color: Theme.text; font.pixelSize: Theme.px(13) }
    PillButton { id: pick; anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter } text: qsTr("Choose…"); onClicked: { dialog.active = true; dialog.item.currentFolder = place.archive.url(place.path); dialog.item.open(); } }
    Loader {
        id: dialog
        active: false
        sourceComponent: FolderDialog { title: place.title; onAccepted: place.path = place.archive.local(selectedFolder) }
    }
}
