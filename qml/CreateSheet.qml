// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

Sheet {
    id: sheet
    required property var app
    readonly property var archive: app.archive
    property var files: []
    property alias format: formats.format
    readonly property string path: place.path.replace(/\/$/, "") + "/" + name.text.trim() + "." + format
    readonly property bool named: name.text.trim() !== "" && !name.text.includes("/") && name.text.trim().length < 200
    readonly property bool good: open && named && archive.canWrite(place.path) && (!secret.on || format !== "zip" || word.text !== "")
    glyph: "archive"
    title: qsTr("New archive")
    subtitle: qsTr("%n item(s)", "", files.length) + ": " + files.slice(0, 20).map(f => f.split("/").pop()).join(", ")
    cardWidth: Theme.px(480)
    first: name.input
    function show(list) {
        files = list;
        place.path = list[0].split("/").slice(0, -1).join("/") || "/";
        name.text = archive.suggest(list);
        secret.on = false;
        word.text = "";
        open = true;
    }
    function run() {
        if (!good)
            return;
        const go = replace => { open = false; app.create(files, path, format, secret.on && format === "zip" ? word.text : "", replace); };
        if (archive.exists(path))
            app.askReplace(path.split("/").pop(), go);
        else
            go(false);
    }
    onAccepted: run()
    TextBox { id: name; width: parent.width; label: qsTr("Name"); onAccepted: sheet.run() }
    Flow {
        id: formats
        property string format: "zip"
        width: parent.width
        spacing: 6
        Repeater {
            model: ["zip", "7z", "tar.zst", "tar.xz", "tar.gz", "tar"]
            Chip { required property string modelData; text: modelData; tint: Theme.accent; set: formats.format === modelData; Accessible.checked: set; onClicked: formats.format = modelData }
        }
    }
    Text {
        width: parent.width
        wrapMode: Text.Wrap
        color: Theme.dim
        font.pixelSize: Theme.px(12)
        text: ({ zip: qsTr("Opens everywhere, and can have a password."), "7z": qsTr("Small, for Windows and Linux. No password from here."), "tar.zst": qsTr("The fastest. For Linux: it keeps permissions and links."), "tar.xz": qsTr("Among the smallest, and slow. For Linux: it keeps permissions and links."), "tar.gz": qsTr("For any Linux, old ones too. It keeps permissions and links."), tar: qsTr("Not compressed: everything in one file.") })[sheet.format]
    }
    Place { id: place; archive: sheet.archive; title: qsTr("Save in") }
    Text { visible: sheet.open && !sheet.archive.canWrite(place.path); width: parent.width; wrapMode: Text.Wrap; text: qsTr("Nothing can be written in this folder. Choose another one."); color: Theme.warning; font.pixelSize: Theme.px(12) }
    Field { visible: sheet.format === "zip"; text: qsTr("Password"); note: qsTr("AES-256. The names of the files stay visible to everyone."); Toggle { id: secret; label: parent.parent.text; onToggled: on => { secret.on = on; if (on) word.input.forceActiveFocus(); } } }
    TextBox {
        id: word
        property bool seen: false
        visible: secret.on && sheet.format === "zip"
        width: parent.width
        secret: !seen
        hint: qsTr("Without it nobody opens the files, not even you")
        room: 6 + Theme.px(28)
        onAccepted: sheet.run()
        GlyphButton { anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter } glyph: word.seen ? "visibility-off" : "visibility"; label: word.seen ? qsTr("Hide") : qsTr("Show"); onClicked: word.seen = !word.seen }
    }
    buttons: [
        PillButton { primary: true; enabled: sheet.good; text: qsTr("Compress"); onClicked: sheet.run() },
        PillButton { text: qsTr("Cancel"); onClicked: sheet.dismiss() }
    ]
}
