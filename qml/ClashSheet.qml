// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// A file is there already.
Sheet {
    id: sheet
    required property var archive
    property var about: ({})
    glyph: "warning"
    tint: Theme.warning
    cardWidth: Theme.px(480)
    title: about.inside ? qsTr("The archive has this file already") : qsTr("This file is there already")
    subtitle: about.name ?? ""
    first: both
    function show(what) {
        about = what;
        all.on = false;
        open = true;
    }
    function choose(which) {
        open = false;
        archive.answer(true, which, all.on, "");
    }
    onAccepted: choose(2)
    onDismissed: archive.answer(false, 3, false, "")
    component Side: Rectangle {
        property string head
        property real size
        property real time
        property bool newer
        width: (parent.width - 10) / 2
        height: Theme.px(66)
        radius: 12
        color: Theme.action
        Text { x: 12; y: Theme.px(9); text: parent.head; color: Theme.dim; font.pixelSize: Theme.px(11) }
        Text { x: 12; y: Theme.px(25); width: parent.width - 24; elide: Text.ElideRight; text: parent.size < 0 ? qsTr("Folder") : sheet.archive.size(parent.size); color: Theme.text; font.pixelSize: Theme.px(13) }
        Text { x: 12; y: Theme.px(43); width: parent.width - 24; elide: Text.ElideRight; text: sheet.archive.date(parent.time) + (parent.newer ? "  " + qsTr("newer") : ""); color: parent.newer ? Theme.good : Theme.dim; font.pixelSize: Theme.px(12) }
    }
    Row {
        width: parent.width
        spacing: 10
        Side { head: sheet.about.inside ? qsTr("In the archive") : qsTr("In the folder"); size: sheet.about.oldSize ?? 0; time: sheet.about.oldTime ?? 0; newer: (sheet.about.oldTime ?? 0) > (sheet.about.time ?? 0) }
        Side { head: sheet.about.inside ? qsTr("The new one") : qsTr("In the archive"); size: sheet.about.size ?? 0; time: sheet.about.time ?? 0; newer: (sheet.about.time ?? 0) > (sheet.about.oldTime ?? 0) }
    }
    Field { text: qsTr("The same for all the others"); Toggle { id: all; label: parent.parent.text; onToggled: on => all.on = on } }
    buttons: [
        PillButton { id: both; primary: true; text: qsTr("Keep both"); onClicked: sheet.choose(2) },
        PillButton { text: qsTr("Replace"); danger: true; onClicked: sheet.choose(0) },
        PillButton { text: qsTr("Skip"); onClicked: sheet.choose(1) },
        PillButton { text: qsTr("Cancel"); onClicked: sheet.dismiss() }
    ]
}
