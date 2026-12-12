import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One thing Claude did on a ticket: said something, used a tool, reported
// progress, hit an error, or finished.
ColumnLayout {
    id: root
    required property var entry
    readonly property string kind: entry.kind
    spacing: 4

    // What Claude said, a progress report, a note or an error.
    Label {
        Layout.fillWidth: true
        visible: root.kind !== "tool" && root.kind !== "result"
        text: root.kind === "progress" ? "▶ " + root.entry.text
            : root.kind === "note" ? root.entry.text + (root.entry.detail ? " · " + root.entry.detail : "")
            : root.entry.text
        textFormat: root.kind === "text" ? Text.MarkdownText : Text.PlainText
        wrapMode: Text.Wrap
        horizontalAlignment: Text.AlignLeft
        topPadding: root.kind === "text" || root.kind === "progress" ? 4 : 0
        font.pixelSize: root.kind === "note" || root.kind === "error" ? 12 : 14
        font.bold: root.kind === "progress"
        color: root.kind === "progress" ? theme.colors.green
             : root.kind === "error" ? theme.colors.red
             : root.kind === "note" ? theme.colors.muted
             : theme.foreground
        linkColor: theme.accent
        onLinkActivated: link => Qt.openUrlExternally(link)
    }

    // A tool call: which tool, and what it was for.
    RowLayout {
        Layout.fillWidth: true
        visible: root.kind === "tool"
        spacing: 8
        Label {
            text: "→"
            color: theme.colors.muted
            font.pixelSize: 12
        }
        Label {
            text: root.entry.text
            font.family: "monospace"
            font.pixelSize: 12
            font.bold: true
            color: theme.colors.blue
        }
        Label {
            Layout.fillWidth: true
            text: root.entry.detail
            font.family: "monospace"
            font.pixelSize: 12
            color: theme.colors.muted
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignLeft
        }
    }

    // The end of a run, with how long it took.
    Rectangle {
        Layout.fillWidth: true
        Layout.topMargin: 6
        visible: root.kind === "result"
        implicitHeight: 1
        color: Qt.alpha(theme.foreground, 0.12)
    }
    RowLayout {
        visible: root.kind === "result"
        spacing: 8
        Label {
            text: root.entry.text
            font.bold: true
            color: root.entry.failed ? theme.colors.red : theme.foreground
        }
        Label {
            text: root.entry.detail
            color: theme.colors.muted
            font.pixelSize: 12
        }
    }
}
