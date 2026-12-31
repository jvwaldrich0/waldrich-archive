// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick

// The task that runs, and how to stop it.
Item {
    id: view
    required property var archive
    readonly property bool measured: archive.done >= 0
    readonly property var names: ({ extract: qsTr("Extracting"), open: qsTr("Opening"), test: qsTr("Testing"), create: qsTr("Compressing"), add: qsTr("Adding"), remove: qsTr("Deleting") })
    implicitHeight: Theme.px(58)
    Accessible.role: Accessible.ProgressBar
    Accessible.name: title.text
    function rest(seconds) {
        return seconds < 0 ? "" : seconds < 60 ? qsTr("%1 s left").arg(Math.max(1, Math.round(seconds))) : seconds < 5400 ? qsTr("%1 min left").arg(Math.round(seconds / 60)) : qsTr("%1 h left").arg(Math.round(seconds / 3600));
    }
    Text {
        id: title
        x: 16
        y: Theme.px(11)
        width: parent.width - 38 - Theme.px(28) - state.width
        elide: Text.ElideMiddle
        text: (view.names[view.archive.task] ?? "") + " " + view.archive.about + (view.archive.waiting ? "  " + qsTr("(%n more)", "", view.archive.waiting) : "")
        textFormat: Text.PlainText
        color: Theme.text
        font { pixelSize: Theme.px(13); weight: Font.Medium }
    }
    Text {
        id: state
        anchors { right: parent.right; rightMargin: 24 + Theme.px(28); baseline: title.baseline }
        text: [view.measured ? Math.floor(view.archive.done * 100) + " %" : "", view.rest(view.archive.left)].filter(x => x).join("  ·  ")
        color: Theme.dim
        font { pixelSize: Theme.px(12); features: ({ "tnum": 1 }) }
    }
    Rectangle {
        id: track
        anchors { left: parent.left; leftMargin: 16; right: parent.right; rightMargin: 24 + Theme.px(28) }
        y: Theme.px(38)
        height: 6
        radius: 3
        color: Theme.dark ? Qt.rgba(1, 1, 1, 0.12) : Qt.rgba(0, 0, 0, 0.1)
        clip: true
        Rectangle {
            property real run: 0
            x: view.measured ? 0 : (track.width + width) * run - width
            width: view.measured ? Math.max(6, track.width * view.archive.done) : track.width * 0.3
            height: 6
            radius: 3
            color: Theme.accent
            Behavior on width { enabled: view.measured; NumberAnimation { duration: Theme.quick } }
            NumberAnimation on run { running: view.visible && !view.measured && Theme.pace > 0; loops: Animation.Infinite; from: 0; to: 1; duration: 1400; easing.type: Easing.InOutSine }
        }
    }
    GlyphButton { anchors { right: parent.right; rightMargin: 14; verticalCenter: parent.verticalCenter } glyph: "close"; label: qsTr("Stop"); above: true; onClicked: view.archive.cancel() }
}
