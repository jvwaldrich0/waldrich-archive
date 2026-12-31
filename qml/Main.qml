// SPDX-License-Identifier: GPL-3.0-or-later
import QtCore
import QtQuick
import QtQuick.Dialogs
import QtQuick.Window

Window {
    id: window
    required property Model archive
    required property string mode // "", or "extract" and "compress" for one task, from the menu of another program
    required property var files
    readonly property bool quick: mode !== ""
    readonly property bool some: archive.some
    readonly property bool filled: visibility === Window.Maximized || visibility === Window.FullScreen
    readonly property bool sheetOpen: [ask, picker, extraction, creation, password, clash, report].some(s => s.open)
    property bool late: false // a quick task that isn't done in a moment shows its window
    property bool leaving: false
    property string verdict // of a quick task that didn't work
    property string made // the archive that is written now

    flags: Qt.Window | Qt.FramelessWindowHint
    color: "transparent"
    title: (quick ? view.names[archive.task] ?? "" : some ? archive.title : "") + (quick || some ? " — " : "") + "Archive"
    visible: mode !== "extract" || late || sheetOpen || verdict !== ""
    width: quick ? 520 : 940
    height: quick ? 460 : 660
    minimumWidth: Math.max(360, Theme.px(360))
    minimumHeight: Math.max(320, Math.min(Theme.px(320), Screen.desktopAvailableHeight * 0.9))

    Settings { property alias format: creation.format }

    function openPath(path) { archive.openPath(path); }
    function openDialog() { opener.active = true; opener.item.currentFolder = archive.url(archive.folder()); opener.item.open(); }
    function pickFiles(folders, done) {
        const from = folders ? folder : several;
        from.active = true;
        from.done = done;
        from.item.currentFolder = archive.url(archive.folder());
        from.item.open();
    }
    function chooseMenu(at, title, done) { picker.show([{ name: qsTr("Files…"), glyph: "description" }, { name: qsTr("A folder…"), glyph: "folder" }], -1, i => pickFiles(i === 1, done), at, title); }
    function newMenu(at) { chooseMenu(at, qsTr("Compress"), urls => creation.show(archive.paths(urls))); }
    function addMenu(at) { chooseMenu(at, qsTr("Add to this folder of the archive"), urls => archive.add(urls)); }
    function create(files, path, format, password, replace) {
        made = path;
        archive.create(files, path, format, password, replace);
    }
    function askReplace(name, go) { ask.show(qsTr("Replace %1?").arg(name), "", qsTr("There is a file with this name. It only goes when the new one is whole."), { yes: qsTr("Replace"), harmful: true, done: () => go(true), other: qsTr("Keep both"), otherwise: () => go(false) }, "warning"); }
    function askDelete() {
        if (archive.editable && archive.picked && !archive.busy)
            ask.show(qsTr("Delete %n item(s) from the archive?", "", archive.picked), "", qsTr("The archive is written again without them. This can't be undone."), { yes: qsTr("Delete"), harmful: true, done: () => archive.remove() }, "warning");
    }
    function received(urls) { // dropped
        const paths = archive.paths(urls);
        if (!paths.length)
            return note.show(why("remote"), "error");
        const packed = paths.length === 1 && /\.(zip|7z|tar|t?gz|t?bz2|tbz|t?xz|t?zst|lz4|lzma|lz|Z|rar|iso|cab|cpio|lzh|lha|xar|ar|deb|rpm|jar)$/i.test(paths[0]);
        if (some && archive.editable && !packed)
            archive.add(urls);
        else if (some && archive.editable)
            ask.show(qsTr("Open %1, or add it to this archive?").arg(paths[0].split("/").pop()), "", "", { yes: qsTr("Open"), done: () => archive.openPath(paths[0]), other: qsTr("Add"), otherwise: () => archive.add(urls) }, "folder-zip");
        else if (packed)
            archive.openPath(paths[0]);
        else
            creation.show(paths);
    }
    function why(what, about) {
        const parts = /\.(part\d+\.rar|r\d\d|z\d\d|7z\.\d+|zip\.\d+|0\d\d)$/i.test(about?.archive ?? about?.name ?? ""), all = {
            notarchive: parts ? qsTr("This is one part of several. Archives in parts can't be opened here.") : qsTr("This isn't an archive that can be read here."),
            damaged: parts ? qsTr("This is one part of several. Archives in parts can't be opened here.") : qsTr("The archive is damaged."),
            password: qsTr("The archive has a password."), locked: qsTr("It is encrypted in a way that can't be read here. Passwords work only for zip."), method: qsTr("It is compressed in a way that isn't known here."),
            nospace: about?.need ? qsTr("There isn't enough room on the disk: it takes %1, and %2 are free.").arg(archive.size(about.need)).arg(archive.size(about.have)) : qsTr("There isn't enough room on the disk."),
            toomuch: qsTr("It holds more than it says, so it was stopped."), toomany: qsTr("It has more than two million files, so it isn't opened."), memory: qsTr("It needs more memory than it may have."),
            unread: qsTr("%1 can't be read.").arg(about?.name ?? ""), shrunk: qsTr("%1 changed while it was read. Try again.").arg(about?.name ?? ""), name: qsTr("The name of %1 can't be written in this format. A tar takes any name.").arg(about?.name ?? ""),
            write: qsTr("It couldn't be written."), missing: qsTr("There is no such file."), denied: qsTr("You don't have the permission for this."), changed: qsTr("Another program changed the archive meanwhile. Nothing was written; try again."),
            stopped: qsTr("The reader of archives stopped, probably because the file is damaged."), check: qsTr("The new archive wasn't right when it was read again, so the old one stayed."), remote: qsTr("Only files on this computer can be opened.")
        };
        return all[what] ?? qsTr("It didn't work.");
    }
    function question(what, about) {
        const no = () => archive.answer(false, 3, false, ""), yes = () => archive.answer(true, 0, false, "");
        if (what === "password")
            password.show(about.name, about.again);
        else if (what === "clash")
            clash.show(about);
        else if (what === "huge")
            ask.show(qsTr("This takes a lot of room"), about.name, qsTr("Extracted it takes %1 or more, much more than the archive itself. Small archives that become huge are sometimes made to fill the disk.").arg(archive.size(about.size)), { yes: qsTr("Extract"), done: yes, never: no }, "warning");
        else if (what === "keep")
            ask.show(qsTr("Not everything can be read"), about.name ? qsTr("Problem at: %1").arg(about.name) : "", qsTr("%n file(s) are whole. Keep these?", "", about.size), { yes: qsTr("Keep them"), done: yes, never: no }, "warning");
        else
            ask.show(qsTr("This can't be read"), about.name, qsTr("Continue without it, and without others that can't be read? They are listed at the end."), { yes: qsTr("Continue"), done: yes, never: no }, "warning");
    }
    function ended(task, what, about) {
        if (leaving)
            return Qt.exit(1);
        if (what === "cancelled") {
            if (mode === "compress")
                return Qt.exit(1);
            if (!quick)
                note.show(qsTr("Stopped. Nothing was left half done."), "info");
            return;
        }
        const failed = what && !about.files ? why(what, about) : "", place = about.path;
        if (quick) {
            if (failed)
                verdict += (verdict ? "\n" : "") + about.archive + ": " + failed;
            else if (what || about.left)
                verdict += (verdict ? "\n" : "") + about.archive + ": " + qsTr("%n file(s) were left out", "", Math.max(1, about.left));
            if (mode === "compress" && !verdict)
                Qt.exit(0);
            return;
        }
        if (failed || (what && task !== "extract"))
            return report.show(qsTr("It didn't work"), failed || why(what, about) + (about.name ? "\n" + about.name : ""), [], 0, null);
        if (task === "extract") {
            const go = () => archive.openFolder(place);
            if (about.left || what)
                report.show(qsTr("Extracted, but not everything"), qsTr("%n file(s) extracted.", "", about.files) + " " + qsTr("%n left out.", "", about.left), about.some, about.left, go);
            else
                note.show(qsTr("%n file(s) extracted", "", about.files) + (about.skipped ? ", " + qsTr("%n skipped", "", about.skipped) : "") + (about.renamed ? ", " + qsTr("%n with a new name", "", about.renamed) : ""), "", qsTr("Open the folder"), go);
        } else if (task === "test")
            about.bad ? report.show(qsTr("The archive is damaged"), qsTr("%n file(s) are whole.", "", about.files) + " " + qsTr("%n are not.", "", about.bad), [], 0, null) : note.show(qsTr("Everything is whole: %n file(s)", "", about.files));
        else if (task === "create") {
            if (about.left)
                report.show(qsTr("Compressed, but not everything"), qsTr("%n left out.", "", about.left), about.some, about.left, null);
            archive.openPath(place);
        } else if (about.left)
            report.show(qsTr("Added, but not everything"), qsTr("%n left out.", "", about.left), about.some, about.left, null);
        else if (task !== "open")
            note.show(qsTr("Saved"));
    }
    function search(on) {
        searching = on;
        if (on)
            box.input.forceActiveFocus();
        else {
            box.text = "";
            archive.look("");
            list.forceActiveFocus();
        }
    }
    property bool searching: false
    function letters() {
        const all = ["", "UTF-8", "CP437", "CP850", "CP852", "CP1252", "CP1250", "CP866", "CP1251", "KOI8-R", "CP932", "GB18030", "BIG5", "EUC-KR", "CP1253", "CP1254", "CP1255", "CP1256"];
        const hints = { CP437: "DOS", CP850: qsTr("Western, DOS"), CP852: qsTr("Central Europe, DOS"), CP1252: qsTr("Western, Windows"), CP1250: qsTr("Central Europe"), CP866: qsTr("Cyrillic, DOS"), CP1251: qsTr("Cyrillic, Windows"), "KOI8-R": qsTr("Cyrillic, Unix"), CP932: qsTr("Japanese"), GB18030: qsTr("Chinese"), BIG5: qsTr("Chinese, traditional"), "EUC-KR": qsTr("Korean"), CP1253: qsTr("Greek"), CP1254: qsTr("Turkish"), CP1255: qsTr("Hebrew"), CP1256: qsTr("Arabic") };
        picker.show(all.map(one => ({ name: one || qsTr("Guess"), symbol: hints[one] ?? "" })), all.indexOf(archive.encoding), i => archive.setEncoding(all[i]), undefined, qsTr("Letters of the names"));
    }
    function run(all, at) { picker.show(all, -1, i => all[i].act(), at); }
    function menu(at) {
        run([
            { name: qsTr("Open…"), symbol: "Ctrl+O", glyph: "folder-open", act: () => openDialog() },
            { name: qsTr("New archive…"), symbol: "Ctrl+N", glyph: "archive", act: () => Qt.callLater(newMenu, at) },
            !archive.remembers ? { name: qsTr("Remember recent archives"), glyph: "history", act: () => archive.remembers = true } : { name: qsTr("Recent…"), symbol: "Ctrl+R", glyph: "history", off: !archive.recent.length, act: () => Qt.callLater(recentMenu, at) },
            { name: qsTr("Extract…"), symbol: "Ctrl+E", glyph: "unarchive", line: true, off: !some, act: () => extraction.show() },
            { name: qsTr("Add files…"), symbol: "Ctrl+Shift+A", glyph: "add", off: !archive.editable, act: () => Qt.callLater(addMenu, at) },
            { name: qsTr("Delete from the archive…"), symbol: qsTr("Del"), glyph: "delete", off: !archive.editable || !archive.picked, act: () => askDelete() },
            { name: qsTr("Test"), symbol: "Ctrl+T", glyph: "fact-check", off: !some, act: () => archive.test() },
            { name: qsTr("Find"), symbol: "Ctrl+F", glyph: "search", line: true, off: !some, act: () => search(true) },
            { name: qsTr("Letters of the names…"), glyph: "translate", off: !archive.oldNames, act: () => Qt.callLater(letters) },
            { name: qsTr("Load again"), symbol: "F5", glyph: "refresh", off: !some, act: () => archive.reload() },
            { name: qsTr("Show in the folder"), glyph: "folder", off: !some, act: () => archive.showFolder(archive.path) },
            { name: qsTr("Close the archive"), symbol: "Ctrl+Shift+W", glyph: "close", off: !some, act: () => archive.closeArchive() }
        ], at);
    }
    function rowMenu(at) {
        run([
            { name: qsTr("Open"), symbol: "Enter", glyph: "open-in-new", off: archive.picked !== 1, act: () => list.actPicked() },
            { name: qsTr("Extract…"), symbol: "Ctrl+E", glyph: "unarchive", act: () => extraction.show() },
            { name: qsTr("Select everything"), symbol: "Ctrl+A", glyph: "select-all", line: true, act: () => archive.pickAll(true) },
            { name: qsTr("Add files…"), symbol: "Ctrl+Shift+A", glyph: "add", off: !archive.editable, act: () => Qt.callLater(addMenu, at) },
            { name: qsTr("Delete from the archive…"), symbol: qsTr("Del"), glyph: "delete", danger: true, line: true, off: !archive.editable || !archive.picked, act: () => askDelete() }
        ], at);
    }
    function recentMenu(at) {
        const all = archive.recent;
        picker.show(all.map(p => ({ name: p.split("/").pop(), symbol: p.split("/").slice(-2, -1)[0] })).concat([{ name: qsTr("Forget these"), glyph: "delete", line: true }, { name: qsTr("Don't remember any"), glyph: "close" }]), -1, i => i < all.length ? archive.openPath(all[i]) : i === all.length ? archive.forgetRecent() : archive.remembers = false, at, qsTr("Recent archives"));
    }

    onSheetOpenChanged: if (!sheetOpen) Qt.callLater(() => { if (!sheetOpen && !searching) list.forceActiveFocus(); })
    onClosing: close => {
        close.accepted = false; // else the end of the last window would say that all went well
        if (!archive.busy)
            return Qt.exit(verdict ? 1 : 0);
        ask.show(qsTr("Stop, and close?"), archive.about, qsTr("Nothing is left half done."), { yes: qsTr("Stop"), harmful: true, no: qsTr("Continue"), done: () => {
            leaving = true;
            archive.busy ? archive.cancel() : Qt.exit(0);
        } }, "warning");
    }
    Component.onCompleted: {
        if (mode === "compress")
            creation.show(files);
        else
            list.forceActiveFocus();
    }
    Timer { running: window.mode === "extract"; interval: 350; onTriggered: window.late = true }

    Connections {
        target: window.archive
        function onUnopened(name, what) { report.show(name, window.why(what, { name: name }), [], 0, null); }
        function onAsked(what, about) { window.question(what, about); }
        function onFinished(task, what, about) {
            password.open = clash.open = false; // it may have been stopped from outside
            if (ask.never)
                ask.open = false;
            window.ended(task, what, about);
        }
        function onAllDone(good) { if (window.verdict === "") Qt.exit(good ? 0 : 1); }
        function onOpened() { window.searching = false; box.text = ""; }
        function onProgram(name) { ask.show(qsTr("%1 can run").arg(name), "", qsTr("It is a program, or a file that starts one, so it isn't opened from here. Extract it first."), { yes: qsTr("Extract…"), done: () => extraction.show() }, "warning"); }
    }
    Frame { id: frame; window: window; radius: 12 }
    Loader {
        id: opener
        active: false
        sourceComponent: FileDialog { title: qsTr("Open an archive"); nameFilters: [qsTr("Archives") + " (*.zip *.7z *.tar *.tar.* *.tgz *.tbz *.tbz2 *.txz *.tzst *.rar *.iso *.gz *.bz2 *.xz *.zst *.lz4 *.lz *.lzma *.Z *.cab *.cpio *.lzh *.lha *.xar *.ar *.deb *.rpm *.jar)", qsTr("All files") + " (*)"]; onAccepted: window.archive.open(selectedFile) }
    }
    Loader {
        id: several
        property var done
        active: false
        sourceComponent: FileDialog { title: qsTr("Choose files"); fileMode: FileDialog.OpenFiles; onAccepted: several.done(selectedFiles) }
    }
    Loader {
        id: folder
        property var done
        active: false
        sourceComponent: FolderDialog { title: qsTr("Choose a folder"); onAccepted: folder.done([selectedFolder]) }
    }

    component Key: Shortcut { enabled: !window.sheetOpen && !window.quick }
    Shortcut { sequences: ["Ctrl+Q", "Ctrl+W"]; onActivated: window.close() }
    Key { sequence: "Ctrl+O"; onActivated: window.openDialog() }
    Key { sequence: "Ctrl+N"; onActivated: window.newMenu(Qt.point(window.width / 2 - 100, 60)) }
    Key { sequence: "Ctrl+R"; onActivated: if (window.archive.recent.length) window.recentMenu() }
    Key { sequence: "Ctrl+E"; onActivated: if (window.some && !window.archive.busy) extraction.show() }
    Key { sequence: "Ctrl+Shift+A"; onActivated: if (window.archive.editable) window.addMenu(Qt.point(window.width / 2 - 100, 60)) }
    Key { sequence: "Ctrl+A"; onActivated: if (!box.input.activeFocus) window.archive.pickAll(true) }
    Key { sequence: "Ctrl+T"; onActivated: if (!window.archive.busy) window.archive.test() }
    Key { sequence: "Ctrl+F"; onActivated: if (window.some) window.search(true) }
    Key { sequence: "Ctrl+Shift+W"; onActivated: window.archive.closeArchive() }
    Key { sequence: "Delete"; enabled: !window.sheetOpen && !box.input.activeFocus; onActivated: window.askDelete() }
    Key { sequence: "F5"; onActivated: window.archive.reload() }
    Key { sequences: ["Alt+Up", "Alt+Left", "Back"]; onActivated: window.archive.up() }
    Key { sequence: "Backspace"; enabled: !window.sheetOpen && !box.input.activeFocus; onActivated: window.archive.up() }
    Key { sequence: "F10"; onActivated: window.menu(Qt.point(window.width, 14 + Theme.px(30))) }
    Key { sequence: "Escape"; onActivated: window.searching ? window.search(false) : window.archive.pickAll(false) }

    Rectangle {
        anchors.fill: parent
        radius: window.filled ? 0 : 12
        color: Theme.glass(frame.blur)
        border.width: window.filled ? 0 : 1
        border.color: Theme.dark ? Qt.rgba(1, 1, 1, 0.13) : Qt.rgba(0, 0, 0, 0.1)
    }
    MouseArea { // any empty spot moves the window
        anchors.fill: parent
        property point from
        onPressed: mouse => { from = Qt.point(mouse.x, mouse.y); }
        onPositionChanged: mouse => {
            if (pressed && Math.hypot(mouse.x - from.x, mouse.y - from.y) > 5)
                window.startSystemMove();
        }
        onDoubleClicked: mouse => {
            if (mouse.y < way.y && !window.quick)
                window.filled ? window.showNormal() : window.showMaximized();
        }
    }

    WindowButtons { x: 18; y: 3.5 + Theme.px(14); window: window }
    Row {
        id: travel
        x: 86
        y: 10
        visible: window.some && !window.quick
        GlyphButton { glyph: "arrow-back"; label: qsTr("Up"); enabled: window.archive.crumbs.length > 0 || window.archive.wanted !== ""; onClicked: window.searching ? window.search(false) : window.archive.up() }
    }
    Text {
        id: name
        readonly property real from: travel.x + (travel.visible ? travel.width : 0) + 10
        readonly property real room: tools.x - 10 - from
        // in the middle of the window, or of the room that is left
        x: Math.max(from, Math.min((window.width - width) / 2, from + room - width))
        y: 10
        height: Theme.px(28)
        width: Math.min(implicitWidth, room)
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideMiddle
        text: window.some && !window.quick ? window.archive.title : "Archive"
        textFormat: Text.PlainText
        color: Theme.text
        font { pixelSize: Theme.px(13); weight: Font.DemiBold }
    }
    Row {
        id: tools
        anchors { right: parent.right; rightMargin: 12 }
        y: 8
        spacing: 2
        visible: !window.quick
        GlyphButton { y: 2; glyph: "add"; label: qsTr("Add files"); visible: window.archive.editable && window.width > Theme.px(460); enabled: !window.archive.busy; onClicked: window.addMenu(mapToItem(null, 0, height + 4)) }
        GlyphButton { y: 2; glyph: "delete"; label: qsTr("Delete from the archive"); visible: window.archive.editable && window.width > Theme.px(460); enabled: window.archive.picked > 0 && !window.archive.busy; onClicked: window.askDelete() }
        GlyphButton { y: 2; glyph: "search"; label: qsTr("Find"); visible: window.some; active: window.searching; onClicked: window.search(!window.searching) }
        GlyphButton { y: 2; glyph: "more-horiz"; label: qsTr("More"); onClicked: window.menu(mapToItem(null, width - 240, height + 4)) }
        Item { width: 6; height: 1; visible: window.some }
        PillButton { visible: window.some; enabled: !window.archive.busy; glyph: window.width > Theme.px(460) ? "" : "unarchive"; primary: true; text: window.width > Theme.px(460) ? qsTr("Extract") : ""; Accessible.name: qsTr("Extract"); onClicked: extraction.show() }
    }

    Item { // where we are
        id: way
        x: 16
        y: 20 + Theme.px(28)
        width: window.width - 32
        height: window.some && !window.quick ? 4 + Theme.px(28) : 0
        visible: height > 0
        clip: true
        Row {
            id: crumbs
            readonly property var parts: [window.archive.title].concat(window.archive.crumbs)
            visible: !window.searching
            x: Math.min(0, way.width - width) // the end is what counts
            height: Theme.px(28)
            Repeater {
                model: crumbs.parts
                Row {
                    id: crumb
                    required property int index
                    required property string modelData
                    readonly property bool last: index === crumbs.parts.length - 1
                    height: Theme.px(28)
                    Text { visible: crumb.index > 0; width: Theme.px(14); height: Theme.px(28); horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter; text: "›"; color: Theme.faint; font.pixelSize: Theme.px(14) }
                    Rectangle {
                        width: Math.min(Theme.px(260), part.implicitWidth) + 14
                        height: Theme.px(28)
                        radius: 9
                        color: touch.containsMouse && !crumb.last ? Theme.hover : "transparent"
                        border { width: activeFocus ? 2 : 0; color: Theme.accent }
                        activeFocusOnTab: !crumb.last
                        Accessible.role: Accessible.Button
                        Accessible.name: crumb.modelData
                        Accessible.onPressAction: window.archive.goTo(crumb.index)
                        Keys.onReturnPressed: window.archive.goTo(crumb.index)
                        Keys.onSpacePressed: window.archive.goTo(crumb.index)
                        Text { id: part; x: 7; width: parent.width - 14; height: Theme.px(28); verticalAlignment: Text.AlignVCenter; elide: Text.ElideMiddle; text: crumb.modelData; textFormat: Text.PlainText; maximumLineCount: 1; color: crumb.last ? Theme.text : Theme.dim; font.pixelSize: Theme.px(13) }
                        MouseArea { id: touch; anchors.fill: parent; hoverEnabled: true; onClicked: window.archive.goTo(crumb.index) }
                    }
                }
            }
        }
        TextBox {
            id: box
            visible: window.searching
            width: parent.width
            height: Theme.px(28)
            radius: 9
            hint: qsTr("Find in the whole archive")
            onEdited: pause.restart()
            Timer { id: pause; interval: 120; onTriggered: window.archive.look(box.text) }
            Keys.onEscapePressed: window.search(false)
            Keys.onDownPressed: list.enterFrom()
            onAccepted: list.enterFrom()
        }
    }
    Rectangle {
        id: paper
        visible: !window.quick
        x: 8
        y: way.y + way.height
        width: window.width - 16
        height: foot.y - y - (foot.height ? 0 : 8)
        radius: 10
        color: Theme.paper
        border.color: Theme.line
        Rectangle { // it isn't whole
            id: warning
            visible: window.archive.damaged && window.some
            x: 1
            y: 1
            width: parent.width - 2
            height: visible ? Theme.px(34) : 0
            radius: 9
            color: Qt.alpha(Theme.warning, 0.16)
            Glyph { x: 12; anchors.verticalCenter: parent.verticalCenter; size: Theme.px(16); name: "warning"; color: Theme.warning }
            Text { x: 22 + Theme.px(16); width: parent.width - x - 12; anchors.verticalCenter: parent.verticalCenter; elide: Text.ElideRight; text: qsTr("The archive is damaged: this is what could be read."); color: Theme.text; font.pixelSize: Theme.px(12) }
        }
        Files {
            id: list
            anchors { fill: parent; margins: 1; topMargin: 1 + warning.height }
            visible: window.some
            opacity: window.archive.loading && slow.on ? 0.4 : 1
            Behavior on opacity { NumberAnimation { duration: Theme.calm } }
            app: window
            onMenuAsked: at => window.rowMenu(at)
        }
        Start { anchors.fill: parent; app: window; visible: !window.some && !window.archive.loading }
        Column {
            anchors.centerIn: parent
            visible: window.archive.loading
            opacity: slow.on ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.calm } }
            spacing: 12
            Text { anchors.horizontalCenter: parent.horizontalCenter; text: qsTr("Reading the list of files…"); color: Theme.dim; font.pixelSize: Theme.px(14) }
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                width: Theme.px(220)
                height: 6
                radius: 3
                color: Theme.hover
                Rectangle { width: Math.max(6, parent.width * window.archive.loaded); height: 6; radius: 3; color: Theme.accent }
            }
            PillButton { anchors.horizontalCenter: parent.horizontalCenter; text: qsTr("Cancel"); onClicked: window.archive.closeArchive() }
            Timer { id: slow; property bool on: false; interval: 250; running: window.archive.loading; onTriggered: on = true; onRunningChanged: if (running) on = false }
        }
    }
    Item {
        id: foot
        visible: height > 0
        x: 8
        width: window.width - 16
        y: window.height - height
        height: window.quick ? 0 : (window.some ? Theme.px(32) : 0) + job.height
        JobView { id: job; width: parent.width; visible: height > 0; height: window.archive.busy ? implicitHeight : 0; clip: true; archive: window.archive; Behavior on height { NumberAnimation { duration: Theme.calm; easing.type: Easing.OutCubic } } }
        Row {
            anchors { left: parent.left; leftMargin: 12; bottom: parent.bottom }
            height: Theme.px(32)
            spacing: 10
            Text {
                height: Theme.px(32)
                verticalAlignment: Text.AlignVCenter
                text: window.archive.picked ? qsTr("%n selected", "", window.archive.picked) + "  ·  " + window.archive.size(window.archive.pickedWeight)
                    : window.archive.wanted ? qsTr("%n found", "", window.archive.count) : qsTr("%n file(s)", "", window.archive.files) + "  ·  " + window.archive.size(window.archive.weight)
                color: Theme.dim
                font.pixelSize: Theme.px(12)
            }
            Chip { anchors.verticalCenter: parent.verticalCenter; implicitHeight: Theme.px(22); visible: window.archive.oldNames; glyph: "translate"; text: window.archive.encoding || qsTr("Old letters"); onClicked: window.letters(); Accessible.description: qsTr("Letters of the names") }
        }
        Text {
            anchors { right: parent.right; rightMargin: 12; bottom: parent.bottom }
            height: Theme.px(32)
            visible: window.width > Theme.px(520)
            verticalAlignment: Text.AlignVCenter
            text: [window.archive.kind, window.archive.encrypted ? qsTr("with a password") : "", window.archive.editable ? "" : qsTr("only for reading"), qsTr("%1 on the disk").arg(window.archive.size(window.archive.onDisk))].filter(x => x).join("  ·  ")
            color: Theme.dim
            font.pixelSize: Theme.px(12)
        }
    }

    Column { // only one task
        visible: window.quick
        anchors { left: parent.left; right: parent.right; margins: 16; verticalCenter: parent.verticalCenter }
        spacing: 14
        JobView { id: view; width: parent.width; visible: window.archive.busy; archive: window.archive }
        Glyph { visible: words.visible; anchors.horizontalCenter: parent.horizontalCenter; size: Theme.px(34); name: "warning"; color: Theme.warning }
        Text { id: words; visible: window.verdict !== "" && !window.archive.busy; width: parent.width; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.Wrap; maximumLineCount: 10; elide: Text.ElideRight; text: window.verdict; textFormat: Text.PlainText; color: Theme.text; font.pixelSize: Theme.px(13) }
        PillButton { visible: words.visible; anchors.horizontalCenter: parent.horizontalCenter; primary: true; text: qsTr("Close"); onClicked: window.close() }
    }

    DropArea {
        id: drop
        anchors.fill: parent
        enabled: !window.quick
        keys: ["text/uri-list"]
        onEntered: drag => { drag.accepted = drag.hasUrls && !window.sheetOpen && !window.archive.busy; }
        onDropped: drop => { const urls = Array.from(drop.urls); /* a copy: it is empty after the drop */ Qt.callLater(() => window.received(urls)); }
        Rectangle { anchors { fill: parent; margins: 8 } visible: drop.containsDrag; radius: 10; color: Qt.alpha(Theme.accent, 0.16); border { width: 2; color: Theme.accent } }
    }

    Toast { id: note; z: 30; lift: 24 + foot.height }
    ExtractSheet { id: extraction; archive: window.archive }
    CreateSheet { id: creation; app: window; onDismissed: if (window.quick) Qt.exit(1) }
    ReportSheet { id: report }
    ClashSheet { id: clash; archive: window.archive }
    PasswordSheet { id: password; archive: window.archive }
    AskSheet { id: ask }
    Picker { id: picker }

    Repeater { // the edges resize the window
        model: window.filled ? [] : [Qt.TopEdge, Qt.BottomEdge, Qt.LeftEdge, Qt.RightEdge, Qt.TopEdge | Qt.LeftEdge, Qt.TopEdge | Qt.RightEdge, Qt.BottomEdge | Qt.LeftEdge, Qt.BottomEdge | Qt.RightEdge]
        MouseArea {
            required property int modelData
            readonly property bool atLeft: modelData & Qt.LeftEdge
            readonly property bool atRight: modelData & Qt.RightEdge
            readonly property bool atTop: modelData & Qt.TopEdge
            readonly property bool atBottom: modelData & Qt.BottomEdge
            readonly property bool corner: (atLeft || atRight) && (atTop || atBottom)
            readonly property int thick: corner ? 10 : 5
            x: atRight ? window.width - thick : atLeft ? 0 : 10
            y: atBottom ? window.height - thick : atTop ? 0 : 10
            width: atLeft || atRight ? thick : window.width - 20
            height: atTop || atBottom ? thick : window.height - 20
            cursorShape: !corner ? (atLeft || atRight ? Qt.SizeHorCursor : Qt.SizeVerCursor) : atLeft === atTop ? Qt.SizeFDiagCursor : Qt.SizeBDiagCursor
            onPressed: window.startSystemResize(modelData)
        }
    }
}
