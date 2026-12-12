import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// A column of tickets that takes drops. On the Flow board it is a column of
// work; on the Plan board, a label. A queue column shows where a drop lands.
Rectangle {
    id: root
    property string title
    property string hint
    property color titleColor: theme.foreground
    // A Plan column shows its label as a chip, with progress.
    property bool chip: false
    property int done: 0
    property int total: 0
    property bool ordered: false
    property bool showStatus: false
    property bool removable: false
    property string label: ""
    property var tickets: []
    property Item dragLayer

    signal dropped(string ticketId, string fromLabel, string beforeId)
    signal removeRequested()
    // Talk the column through with Claude.
    signal askRequested()

    color: drop.containsDrag ? Qt.alpha(theme.accent, 0.06) : Qt.alpha(theme.foreground, 0.025)
    radius: Math.min(8, theme.radius)
    border.width: 1
    border.color: drop.containsDrag ? Qt.alpha(theme.accent, 0.6) : Qt.alpha(theme.foreground, 0.07)

    // The ticket a drop at this y lands before, or "" for the end.
    function beforeIdAt(y) {
        const inList = list.mapFromItem(root, 0, y).y + list.contentY
        for (let i = 0; i < tickets.length; ++i) {
            const item = list.itemAtIndex(i)
            if (item && inList < item.y + item.height / 2)
                return tickets[i].id
        }
        return ""
    }
    function markerY(y) {
        const before = beforeIdAt(y)
        for (let i = 0; i < tickets.length; ++i) {
            if (tickets[i].id === before) {
                const item = list.itemAtIndex(i)
                return item ? list.mapToItem(root, 0, item.y - list.contentY - 4).y : 0
            }
        }
        const last = list.itemAtIndex(tickets.length - 1)
        return last ? list.mapToItem(root, 0, last.y + last.height - list.contentY + 4).y : list.y
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 2
            Layout.rightMargin: 2
            spacing: 6
            Label {
                text: root.title
                font.pixelSize: 13
                font.bold: true
                color: root.chip ? (Qt.colorEqual(root.titleColor, "transparent") ? theme.foreground : root.titleColor) : root.titleColor
                elide: Text.ElideRight
                Layout.maximumWidth: root.width - 90
                leftPadding: root.chip ? 8 : 0
                rightPadding: root.chip ? 8 : 0
                topPadding: root.chip ? 1 : 0
                bottomPadding: root.chip ? 1 : 0
                background: Rectangle {
                    visible: root.chip
                    radius: 9
                    color: Qt.alpha(root.titleColor, 0.18)
                }
            }
            Label {
                text: root.chip ? qsTr("%1 of %2 done").arg(root.done).arg(root.total) : root.tickets.length
                font.pixelSize: 11
                font.family: "monospace"
                color: theme.colors.muted
            }
            Item { Layout.fillWidth: true }
            AbstractButton {
                id: askButton
                objectName: "askButton"
                visible: root.tickets.length > 0
                focusPolicy: Qt.NoFocus
                leftPadding: 7
                rightPadding: 7
                topPadding: 2
                bottomPadding: 2
                text: qsTr("Ask")
                onClicked: root.askRequested()
                ToolTip.visible: hovered
                ToolTip.delay: 400
                ToolTip.text: qsTr("Talk these tickets through with Claude")
                contentItem: Label {
                    text: askButton.text
                    font.pixelSize: 11
                    color: askButton.hovered ? theme.accent : theme.colors.muted
                }
                background: Rectangle {
                    radius: Math.min(4, theme.radius)
                    color: "transparent"
                    border.width: 1
                    border.color: askButton.hovered ? Qt.alpha(theme.accent, 0.6) : Qt.alpha(theme.foreground, 0.15)
                }
            }
            ToolButton {
                visible: root.removable
                text: "×"
                implicitWidth: 24
                implicitHeight: 24
                padding: 0
                focusPolicy: Qt.NoFocus
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Stop planning with this label")
                onClicked: root.removeRequested()
            }
        }
        Label {
            Layout.fillWidth: true
            Layout.leftMargin: 2
            visible: root.hint !== "" && !root.chip
            text: root.hint
            horizontalAlignment: Text.AlignLeft
            font.pixelSize: 11
            color: theme.colors.muted
            elide: Text.ElideRight
        }
        Rectangle {
            Layout.fillWidth: true
            visible: root.chip && root.total > 0
            implicitHeight: 4
            radius: 2
            color: Qt.alpha(theme.foreground, 0.1)
            Rectangle {
                width: parent.width * (root.total > 0 ? root.done / root.total : 0)
                height: parent.height
                radius: 2
                color: theme.colors.green
            }
        }

        ListView {
            id: list
            objectName: "list"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 8
            model: root.tickets
            boundsBehavior: Flickable.StopAtBounds
            delegate: TicketCard {
                required property var modelData
                width: ListView.view.width
                ticket: modelData
                fromLabel: root.label
                dragLayer: root.dragLayer
                showStatus: root.showStatus
            }
            Label {
                anchors.centerIn: parent
                visible: root.tickets.length === 0
                text: qsTr("Drop tickets here")
                font.pixelSize: 12
                color: Qt.alpha(theme.foreground, 0.35)
            }
        }
    }

    // Where a dropped ticket will land in the queue.
    Rectangle {
        visible: root.ordered && drop.containsDrag
        x: 8
        width: root.width - 16
        height: 2
        radius: 1
        color: theme.accent
        y: drop.markerY
    }

    DropArea {
        id: drop
        anchors.fill: parent
        keys: ["ticket"]
        property real markerY: 0
        onPositionChanged: drag => markerY = root.markerY(drag.y)
        onEntered: drag => markerY = root.markerY(drag.y)
        onDropped: drop => {
            const card = drop.source as TicketCard
            if (!card)
                return
            root.dropped(card.ticketId, card.fromLabel, root.ordered ? root.beforeIdAt(drop.y) : "")
        }
    }
}
