// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A question with up to three answers.
Sheet {
    id: sheet
    property string text
    property string warning
    property string yes
    property string other
    property string no
    property bool harmful: false // yes loses something
    property bool otherHarmful: false
    property var done: null
    property var otherwise: null
    property var never: null // when it is left
    cardWidth: Theme.px(500)
    light: true
    tint: glyph === "warning" ? Theme.warning : Theme.accent
    first: harmful ? leave : end
    onDismissed: never?.()
    // answers: { yes, done, harmful, other, otherwise, otherHarmful, no, never }
    function show(title, text, warning, answers, glyph) {
        sheet.glyph = glyph;
        sheet.title = title;
        sheet.text = text;
        sheet.warning = warning;
        sheet.yes = answers.yes;
        sheet.done = answers.done;
        sheet.harmful = answers.harmful ?? false;
        sheet.other = answers.other ?? "";
        sheet.otherHarmful = answers.otherHarmful ?? false;
        sheet.otherwise = answers.otherwise ?? null;
        sheet.no = answers.no ?? qsTr("Cancel");
        sheet.never = answers.never ?? null;
        open = true;
    }
    component Words: Text {
        visible: text !== ""
        width: parent.width
        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
        lineHeight: 1.12
        textFormat: Text.PlainText
        color: Theme.text
        font.pixelSize: Theme.px(13)
    }
    Rectangle {
        visible: sheet.text !== ""
        width: parent.width
        height: words.height + 20
        radius: 10
        color: Theme.action
        Words { id: words; x: 12; y: 10; width: parent.width - 24; text: sheet.text; maximumLineCount: 9; elide: Text.ElideRight }
    }
    Words { text: sheet.warning; color: Theme.warning }
    buttons: [
        PillButton { id: end; text: sheet.yes; primary: true; danger: sheet.harmful; onClicked: { sheet.open = false; sheet.done(); } KeyNavigation.left: third.visible ? third : leave },
        PillButton { id: third; visible: sheet.other !== ""; danger: sheet.otherHarmful; text: sheet.other; onClicked: { sheet.open = false; sheet.otherwise(); } KeyNavigation.left: leave; KeyNavigation.right: end },
        PillButton { id: leave; text: sheet.no; onClicked: sheet.dismiss(); KeyNavigation.right: third.visible ? third : end }
    ]
}
