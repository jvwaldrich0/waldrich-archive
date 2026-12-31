// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// What is in the folder of the archive that is shown.
Item {
    id: files
    required property var app
    readonly property var archive: app.archive
    readonly property bool dates: width > Theme.px(520)
    readonly property bool sizes: width > Theme.px(330)
    property string typed
    signal menuAsked(point at)

    function act(row) {
        if (archive.data(archive.index(row, 0), 257)) // folder
            archive.enter(row);
        else
            archive.openFile(row);
    }
    function actPicked() {
        for (let i = 0; i < list.count; ++i)
            if (archive.isPicked(i))
                return act(i);
    }
    function enterFrom() { // from the field above
        forceActiveFocus();
        go(0, null);
    }
    function go(to, event) {
        if (!list.count)
            return;
        to = Math.max(0, Math.min(list.count - 1, to));
        const how = event && event.modifiers & Qt.ShiftModifier ? "to" : event && event.modifiers & Qt.ControlModifier ? "" : "only";
        list.currentIndex = to;
        list.positionViewAtIndex(to, ListView.Contain);
        if (how)
            archive.pick(to, how);
    }
    Timer { id: pause; interval: 900; onTriggered: files.typed = "" }
    Keys.onPressed: event => {
        const page = Math.max(1, Math.floor(list.height / Theme.px(34)) - 1), at = list.currentIndex, plain = !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier));
        event.accepted = true;
        if (event.modifiers & Qt.AltModifier)
            event.accepted = false;
        else if (event.key === Qt.Key_Down)
            go(at + 1, event);
        else if (event.key === Qt.Key_Up)
            go(at < 0 ? 0 : at - 1, event);
        else if (event.key === Qt.Key_PageDown)
            go(at + page, event);
        else if (event.key === Qt.Key_PageUp)
            go(at - page, event);
        else if (event.key === Qt.Key_Home)
            go(0, event);
        else if (event.key === Qt.Key_End)
            go(list.count - 1, event);
        else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
            at >= 0 ? act(at) : event.accepted = false;
        else if (event.key === Qt.Key_Space && typed === "" && at >= 0)
            archive.pick(at, "turn");
        else if (event.key === Qt.Key_Menu && at >= 0)
            menuAsked(mapToItem(null, 60, head.height + (at + 1) * Theme.px(34) - list.contentY));
        else if (plain && event.text.length === 1 && event.text >= " ") { // the start of a name
            typed += event.text;
            pause.restart();
            const row = archive.rowOf(typed, typed.length === 1 ? at + 1 : Math.max(0, at));
            if (row >= 0)
                go(row, null);
        } else
            event.accepted = false;
    }
    Connections {
        target: files.archive
        function onMoved() {
            list.currentIndex = -1;
            for (let i = 0; i < Math.min(list.count, 2000) && files.archive.picked === 1; ++i)
                if (files.archive.isPicked(i)) { // the folder one came out of
                    list.currentIndex = i;
                    break;
                }
            Qt.callLater(() => list.currentIndex >= 0 ? list.positionViewAtIndex(list.currentIndex, ListView.Center) : list.positionViewAtBeginning());
        }
        function onPickedChanged() { if (list.currentIndex < 0 || !files.archive.isPicked(list.currentIndex)) for (let i = 0; files.archive.picked === 1 && i < Math.min(list.count, 2000); ++i) if (files.archive.isPicked(i)) { list.currentIndex = i; break; } }
    }

    component Head: Item {
        id: title
        property string key
        property string text
        property bool atRight: false
        readonly property bool on: files.archive.sort === key
        height: Theme.px(28)
        activeFocusOnTab: true
        Accessible.role: Accessible.Button
        Accessible.name: qsTr("Sort by: %1").arg(text)
        Accessible.onPressAction: files.archive.sortBy(key)
        Keys.onSpacePressed: files.archive.sortBy(key)
        Keys.onReturnPressed: files.archive.sortBy(key)
        Rectangle { anchors { fill: parent; margins: -2 } visible: title.activeFocus; radius: 6; color: "transparent"; border { width: 2; color: Theme.accent } }
        Row {
            anchors.verticalCenter: parent.verticalCenter
            x: title.atRight ? parent.width - width : 0
            spacing: 4
            Text { text: title.text; color: title.on || touch.containsMouse ? Theme.text : Theme.dim; font { pixelSize: Theme.px(11); weight: Font.Medium } }
            Glyph { anchors.verticalCenter: parent.verticalCenter; visible: title.on; size: Theme.px(12); name: files.archive.down ? "arrow-upward" : "arrow-downward"; color: Theme.dim }
        }
        MouseArea { id: touch; anchors.fill: parent; hoverEnabled: true; onClicked: files.archive.sortBy(title.key) }
    }
    Item {
        id: head
        width: parent.width
        height: Theme.px(30)
        Head { x: 26 + Theme.px(18); y: 1; width: Theme.px(120); key: "name"; text: qsTr("Name") }
        Head { visible: files.sizes; x: parent.width - 4 - Theme.px(files.dates ? 240 : 100); y: 1; width: Theme.px(90); key: "size"; text: qsTr("Size"); atRight: true }
        Head { visible: files.dates; x: parent.width - Theme.px(140); y: 1; width: Theme.px(130) - 4; key: "date"; text: qsTr("Date"); atRight: true }
        Rectangle { y: parent.height - 1; width: parent.width; height: 1; color: Theme.line }
    }
    ListView {
        id: list
        anchors { fill: parent; topMargin: head.height; margins: 4; bottomMargin: 0 }
        clip: true
        model: files.archive
        boundsBehavior: Flickable.StopAtBounds
        acceptedButtons: Qt.NoButton
        currentIndex: -1
        highlightMoveDuration: 0
        reuseItems: true
        bottomMargin: 4
        Accessible.role: Accessible.List
        Accessible.name: qsTr("Files")
        delegate: Rectangle {
            id: row
            required property int index
            required property string name
            required property bool folder
            required property var size
            required property var date
            required property string glyph
            required property bool chosen
            required property string place
            required property bool locked
            required property string target
            width: list.width
            height: Theme.px(34)
            radius: 8
            color: chosen ? Qt.alpha(Theme.accent, 0.26) : area.containsMouse ? Theme.hover : "transparent"
            border { width: ListView.isCurrentItem && files.activeFocus ? 1.5 : 0; color: Qt.alpha(Theme.accent, 0.8) }
            Accessible.role: Accessible.ListItem
            Accessible.name: name + (folder ? ", " + qsTr("folder") : "") + ", " + files.archive.size(size)
            Accessible.selected: chosen
            Accessible.onPressAction: files.act(index)
            Glyph { x: 12; anchors.verticalCenter: parent.verticalCenter; size: Theme.px(18); name: row.glyph; color: row.folder ? Theme.accent : Theme.dim }
            Text {
                id: label
                x: 22 + Theme.px(18)
                width: Math.min(implicitWidth, room)
                readonly property real room: row.width - x - 10 - Theme.px(files.dates ? 230 : files.sizes ? 92 : 0) - (row.locked ? 5 + Theme.px(13) : 0)
                anchors.verticalCenter: parent.verticalCenter
                elide: Text.ElideMiddle
                text: row.name
                textFormat: Text.PlainText
                maximumLineCount: 1
                color: Theme.text
                font.pixelSize: Theme.px(13)
            }
            Text { // where it is, or where it leads
                anchors { left: label.right; leftMargin: 10; verticalCenter: parent.verticalCenter }
                width: Math.max(0, label.room - label.width - 10)
                visible: width > 40
                elide: Text.ElideMiddle
                text: row.target ? "→ " + row.target : row.place
                textFormat: Text.PlainText
                maximumLineCount: 1
                color: Theme.faint
                font.pixelSize: Theme.px(12)
            }
            Glyph { visible: row.locked; x: label.x + label.room + 4; anchors.verticalCenter: parent.verticalCenter; size: Theme.px(13); name: "lock"; color: Theme.faint }
            Text { visible: files.sizes; x: row.width - Theme.px(files.dates ? 240 : 100); width: Theme.px(90); anchors.verticalCenter: parent.verticalCenter; horizontalAlignment: Text.AlignRight; text: files.archive.size(row.size); color: Theme.dim; font { pixelSize: Theme.px(12); features: ({ "tnum": 1 }) } }
            Text { visible: files.dates; x: row.width - Theme.px(140); width: Theme.px(130); anchors.verticalCenter: parent.verticalCenter; horizontalAlignment: Text.AlignRight; elide: Text.ElideRight; text: files.archive.date(row.date); color: Theme.dim; font { pixelSize: Theme.px(12); features: ({ "tnum": 1 }) } }
            MouseArea {
                id: area
                property point from
                property bool late: false // one of several that are picked: only the release chooses it alone
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onPressed: mouse => {
                    files.forceActiveFocus();
                    from = Qt.point(mouse.x, mouse.y);
                    late = false;
                    if (mouse.button === Qt.RightButton) {
                        if (!row.chosen)
                            files.archive.pick(row.index, "only");
                        list.currentIndex = row.index;
                        files.menuAsked(mapToItem(null, mouse.x, mouse.y));
                        return;
                    }
                    list.currentIndex = row.index;
                    if (mouse.modifiers & Qt.ShiftModifier)
                        files.archive.pick(row.index, "to");
                    else if (mouse.modifiers & Qt.ControlModifier)
                        files.archive.pick(row.index, "turn");
                    else if (row.chosen)
                        late = true;
                    else
                        files.archive.pick(row.index, "only");
                }
                onReleased: mouse => { if (late) files.archive.pick(row.index, "only"); }
                onPositionChanged: mouse => {
                    if (!(pressedButtons & Qt.LeftButton) || Math.hypot(mouse.x - from.x, mouse.y - from.y) < 10 || !row.chosen)
                        return;
                    late = false;
                    files.archive.dragOut(files);
                }
                onDoubleClicked: mouse => { if (mouse.button === Qt.LeftButton && !(mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))) files.act(row.index); }
            }
        }
        MouseArea { // below the last one
            parent: list
            z: -1
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            onPressed: mouse => {
                files.forceActiveFocus();
                files.archive.pickAll(false);
                if (mouse.button === Qt.RightButton)
                    files.menuAsked(mapToItem(null, mouse.x, mouse.y));
            }
        }
    }
    Bar { anchors { right: parent.right; top: parent.top; bottom: parent.bottom; topMargin: head.height + 2; bottomMargin: 2; rightMargin: 1 } position: list.visibleArea.yPosition / Math.max(0.000001, 1 - list.visibleArea.heightRatio); part: list.contentHeight > list.height ? list.visibleArea.heightRatio : 1; onAsked: at => list.contentY = at * (list.contentHeight - list.height + 4) }
    Column {
        anchors.centerIn: parent
        visible: files.archive.some && list.count === 0
        spacing: 8
        Glyph { anchors.horizontalCenter: parent.horizontalCenter; size: Theme.px(30); name: files.archive.wanted ? "search" : "folder-open"; color: Theme.faint }
        Text { text: files.archive.wanted ? qsTr("Nothing has this name") : qsTr("Nothing in here"); color: Theme.dim; font.pixelSize: Theme.px(13) }
    }
}
