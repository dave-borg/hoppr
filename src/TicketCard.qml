import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One ticket. Drag it to another column; click it to open the issue.
Item {
    id: root
    required property var ticket
    // The Plan column it sits in, so a drop knows which label to take off.
    property string fromLabel: ""
    // Where the card is lifted to while dragging, so no column clips it.
    property Item dragLayer
    property bool showStatus: false

    readonly property string ticketId: ticket.id
    readonly property var repoColors: [theme.colors.blue, theme.colors.magenta, theme.colors.cyan,
                                       theme.colors.orange, theme.colors.green, theme.colors.yellow]
    readonly property color repoColor: repoColors[ticket.repoIndex % repoColors.length]
    readonly property bool blocked: ticket.column === "blocked"
    readonly property bool running: ticket.column === "in-progress" && ticket.queuePosition === 1 && ticket.step !== ""

    implicitHeight: card.implicitHeight
    implicitWidth: 240

    function statusText(column) {
        switch (column) {
        case "backlog": return qsTr("Backlog")
        case "ready": return qsTr("Ready")
        case "in-progress": return qsTr("Queued")
        case "blocked": return qsTr("Blocked")
        case "in-review": return qsTr("Review")
        default: return qsTr("Done")
        }
    }
    function statusColor(column) {
        switch (column) {
        case "ready": return theme.colors.blue
        case "in-progress": return theme.colors.green
        case "blocked": return theme.colors.red
        case "in-review": return theme.colors.magenta
        case "done": return theme.colors.green
        default: return theme.colors.muted
        }
    }

    Rectangle {
        id: card
        objectName: "card"
        width: root.width
        implicitHeight: content.implicitHeight + 20
        height: implicitHeight
        radius: Math.min(6, theme.radius)
        color: Qt.tint(theme.background, Qt.alpha(theme.foreground, hover.hovered ? 0.10 : 0.06))
        border.width: 1
        border.color: drag.active ? theme.accent
                    : root.blocked ? theme.colors.red
                    : root.running ? theme.colors.green
                    : Qt.tint(theme.background, Qt.alpha(theme.foreground, 0.12))
        opacity: ticket.column === "done" && !drag.active ? 0.7 : 1
        rotation: drag.active ? -1.5 : 0

        Drag.active: drag.active
        Drag.source: root
        Drag.keys: ["ticket"]
        Drag.hotSpot.x: width / 2
        Drag.hotSpot.y: 12

        states: State {
            when: drag.active
            ParentChange { target: card; parent: root.dragLayer }
        }

        HoverHandler { id: hover; cursorShape: drag.active ? Qt.ClosedHandCursor : Qt.PointingHandCursor }
        DragHandler {
            id: drag
            onActiveChanged: {
                if (!active) {
                    card.Drag.drop()
                    card.x = 0
                    card.y = 0
                }
            }
        }
        TapHandler { onTapped: Qt.openUrlExternally(ticket.url) }

        ColumnLayout {
            id: content
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 6

            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                Label {
                    visible: ticket.queuePosition > 0
                    text: root.running ? qsTr("▶ Running") : ticket.queuePosition.toLocaleString(Qt.locale(), 'f', 0)
                    font.family: "monospace"
                    font.pixelSize: 11
                    font.bold: true
                    color: root.running ? theme.colors.green : theme.foreground
                }
                Label {
                    text: ticket.tag
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: root.repoColor
                    leftPadding: 6
                    rightPadding: 6
                    topPadding: 1
                    bottomPadding: 1
                    background: Rectangle { color: Qt.alpha(root.repoColor, 0.16); radius: Math.min(3, theme.radius) }
                }
                Label {
                    text: "#" + ticket.number
                    font.family: "monospace"
                    font.pixelSize: 11
                    color: theme.colors.muted
                }
                Item { Layout.fillWidth: true }
                Label {
                    visible: root.showStatus
                    text: root.statusText(ticket.column)
                    font.pixelSize: 10
                    font.bold: true
                    font.capitalization: Font.AllUppercase
                    color: root.statusColor(ticket.column)
                }
            }

            Label {
                Layout.fillWidth: true
                text: ticket.title
                // Written left to right so mirroring puts it on the right.
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
                font.pixelSize: 13
                font.weight: Font.Medium
            }

            Label {
                Layout.fillWidth: true
                visible: root.running
                text: ticket.step
                horizontalAlignment: Text.AlignLeft
                font.pixelSize: 11
                color: theme.colors.muted
                elide: Text.ElideRight
            }

            Label {
                Layout.fillWidth: true
                visible: root.blocked && ticket.question !== ""
                text: ticket.question
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.Wrap
                maximumLineCount: 4
                elide: Text.ElideRight
                font.pixelSize: 12
                padding: 8
                background: Rectangle { color: Qt.alpha(theme.colors.red, 0.10); radius: Math.min(4, theme.radius) }
            }

            Flow {
                Layout.fillWidth: true
                visible: ticket.labels.length > 0
                spacing: 4
                Repeater {
                    model: ticket.labels
                    delegate: Label {
                        required property var modelData
                        text: modelData.name
                        font.pixelSize: 10
                        font.family: "monospace"
                        leftPadding: 6
                        rightPadding: 6
                        topPadding: 1
                        bottomPadding: 1
                        background: Rectangle {
                            radius: 8
                            color: "transparent"
                            border.width: 1
                            border.color: Qt.alpha(modelData.color, 0.8)
                        }
                    }
                }
            }
        }
    }
}
