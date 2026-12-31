// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// What was left out, and why.
Sheet {
    id: sheet
    property string text
    property var rows: []
    property int more: 0
    property var folder: null
    glyph: "info"
    tint: Theme.warning
    light: true
    cardWidth: Theme.px(520)
    first: end
    function show(title, text, some, count, folder) {
        const why = [qsTr("leads out of the folder"), qsTr("the name is too long"), qsTr("a device, or a link to a file that isn't in the archive"), qsTr("a link that leads out of the folder"), qsTr("damaged"), qsTr("couldn't be written or read")];
        sheet.title = title;
        sheet.text = text;
        sheet.rows = some.map(one => ({ name: one.slice(2), why: why[+one[0]] }));
        sheet.more = count - some.length;
        sheet.folder = folder;
        open = true;
    }
    onAccepted: open = false
    Text { visible: text !== ""; width: parent.width; wrapMode: Text.Wrap; text: sheet.text; textFormat: Text.PlainText; color: Theme.text; font.pixelSize: Theme.px(13) }
    ListView {
        id: list
        visible: count > 0
        width: parent.width
        height: Math.min(contentHeight, Theme.px(220))
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: sheet.rows
        delegate: Item {
            required property var modelData
            width: list.width
            height: Theme.px(40)
            Text { width: parent.width; y: 4; elide: Text.ElideMiddle; maximumLineCount: 1; text: parent.modelData.name; textFormat: Text.PlainText; color: Theme.text; font.pixelSize: Theme.px(13) }
            Text { y: Theme.px(21); text: parent.modelData.why; color: Theme.dim; font.pixelSize: Theme.px(11) }
        }
    }
    Text { visible: sheet.more > 0; text: qsTr("and %n more", "", sheet.more); color: Theme.dim; font.pixelSize: Theme.px(12) }
    buttons: [
        PillButton { id: end; primary: true; text: qsTr("Done"); onClicked: { sheet.open = false; } },
        PillButton { visible: !!sheet.folder; text: qsTr("Open the folder"); onClicked: { sheet.open = false; sheet.folder(); } }
    ]
}
