// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

Sheet {
    id: sheet
    required property var archive
    property bool onlyPicked: false
    readonly property bool good: open && archive.canWrite(place.path)
    glyph: "unarchive"
    light: true
    title: onlyPicked ? qsTr("Extract %n item(s)", "", archive.picked) : qsTr("Extract everything")
    subtitle: archive.title
    first: go
    function show() {
        onlyPicked = archive.picked > 0;
        place.path = archive.folder();
        own.on = !onlyPicked && !archive.single;
        out.on = false;
        open = true;
    }
    function run() {
        if (!good)
            return;
        open = false;
        archive.extract(archive.url(place.path), own.on && !onlyPicked, out.on, onlyPicked);
    }
    onAccepted: run()
    Place { id: place; archive: sheet.archive; title: qsTr("Extract into") }
    Text { visible: sheet.open && !sheet.good; width: parent.width; wrapMode: Text.Wrap; text: qsTr("Nothing can be written in this folder. Choose another one."); color: Theme.warning; font.pixelSize: Theme.px(12) }
    Field { visible: sheet.archive.picked > 0; text: qsTr("Only what is selected"); Toggle { label: parent.parent.text; on: sheet.onlyPicked; onToggled: on => sheet.onlyPicked = on } }
    Field { visible: !sheet.onlyPicked; text: qsTr("In a new folder"); note: qsTr("With the name of the archive, never into one that is there"); Toggle { id: own; label: parent.parent.text; onToggled: on => own.on = on } }
    Field { text: qsTr("Also links that lead out of the folder"); note: qsTr("They are left out otherwise, as they can point to any file of yours"); Toggle { id: out; label: parent.parent.text; onToggled: on => out.on = on } }
    buttons: [
        PillButton { id: go; primary: true; enabled: sheet.good; text: qsTr("Extract"); onClicked: sheet.run() },
        PillButton { text: qsTr("Cancel"); onClicked: sheet.dismiss() }
    ]
}
