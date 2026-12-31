// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

Sheet {
    id: sheet
    required property var archive
    property bool again: false
    glyph: "lock"
    title: qsTr("This archive has a password")
    cardWidth: Theme.px(420)
    first: word.input
    function show(name, again) {
        subtitle = name;
        sheet.again = again;
        word.text = "";
        word.seen = false;
        open = true;
    }
    function run() {
        if (word.text === "")
            return;
        open = false;
        archive.answer(true, 0, false, word.text);
        word.text = "";
    }
    onAccepted: run()
    onDismissed: archive.answer(false, 3, false, "")
    TextBox {
        id: word
        property bool seen: false
        width: parent.width
        secret: !seen
        hint: qsTr("Password")
        room: 6 + Theme.px(28)
        onAccepted: sheet.run()
        GlyphButton { anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter } glyph: word.seen ? "visibility-off" : "visibility"; label: word.seen ? qsTr("Hide") : qsTr("Show"); onClicked: word.seen = !word.seen }
    }
    Text { visible: sheet.again; text: qsTr("That wasn't it. Try again."); color: Theme.warning; font.pixelSize: Theme.px(12) }
    buttons: [
        PillButton { primary: true; enabled: word.text !== ""; text: qsTr("Open"); onClicked: sheet.run() },
        PillButton { text: qsTr("Cancel"); onClicked: sheet.dismiss() }
    ]
}
