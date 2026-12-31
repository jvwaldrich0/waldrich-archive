// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// Before there is an archive.
Item {
    id: start
    required property var app
    readonly property var recent: app.archive.recent
    Column {
        anchors.centerIn: parent
        width: Math.min(Theme.px(420), parent.width - 48)
        spacing: 14
        Image { anchors.horizontalCenter: parent.horizontalCenter; source: "qrc:/icon.svg"; sourceSize: Qt.size(72, 72) }
        Text { width: parent.width; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.Wrap; text: qsTr("Open an archive, or drop files here to compress them"); color: Theme.text; font { pixelSize: Theme.px(17); weight: Font.DemiBold } }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 8
            PillButton { primary: true; text: qsTr("Open…"); onClicked: start.app.openDialog() }
            PillButton { text: qsTr("New archive…"); onClicked: start.app.newMenu(mapToItem(null, 0, height + 4)) }
        }
        Item { width: 1; height: 4; visible: list.count > 0 }
        Repeater {
            id: list
            model: start.recent.slice(0, Math.max(0, Math.min(6, Math.floor((start.height - Theme.px(250)) / (10 + Theme.px(40))))))
            Rectangle {
                id: one
                required property string modelData
                width: parent.width
                height: Theme.px(40)
                radius: 10
                color: area.containsMouse ? Theme.hover : Theme.row
                border { width: activeFocus ? 2 : 0; color: Theme.accent }
                activeFocusOnTab: true
                Accessible.role: Accessible.Button
                Accessible.name: file.text
                Accessible.onPressAction: start.app.archive.openPath(modelData)
                Keys.onReturnPressed: start.app.archive.openPath(modelData)
                Keys.onSpacePressed: start.app.archive.openPath(modelData)
                Behavior on color { ColorAnimation { duration: Theme.quick } }
                Glyph { x: 12; anchors.verticalCenter: parent.verticalCenter; size: Theme.px(17); name: "folder-zip"; color: Theme.dim }
                Text { id: file; x: 21 + Theme.px(17); width: Math.min(implicitWidth, parent.width - x - 12); anchors.verticalCenter: parent.verticalCenter; elide: Text.ElideMiddle; text: one.modelData.split("/").pop(); textFormat: Text.PlainText; color: Theme.text; font.pixelSize: Theme.px(13) }
                Text { anchors { left: file.right; leftMargin: 10; right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter } horizontalAlignment: Text.AlignRight; elide: Text.ElideLeft; text: one.modelData.split("/").slice(-2, -1)[0]; textFormat: Text.PlainText; color: Theme.faint; font.pixelSize: Theme.px(12) }
                MouseArea { id: area; anchors.fill: parent; hoverEnabled: true; onClicked: start.app.archive.openPath(one.modelData) }
            }
        }
    }
}
