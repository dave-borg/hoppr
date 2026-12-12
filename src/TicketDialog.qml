import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// One ticket: what it says, where it is, and what can be done with it from
// here: answer Claude's question, open its Claude session, stop it.
Dialog {
    id: root
    anchors.centerIn: Overlay.overlay
    width: Math.min(hasRun ? 880 : 720, Overlay.overlay ? Overlay.overlay.width - 40 : 720)
    // A ticket that has run opens tall, for its activity.
    height: Math.min(hasRun ? 900 : implicitHeight, Overlay.overlay ? Overlay.overlay.height - 40 : 760)
    modal: true
    focus: true
    padding: 20
    topPadding: 16

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    property string ticketId: ""
    property var ticket: ({})
    property string kind: "none"
    property string problem: ""
    readonly property bool blocked: ticket.column === "blocked"
    readonly property bool hasRun: (ticket.session || "") !== ""
    property string page: "activity"

    function show(id) {
        ticketId = id
        problem = ""
        answerField.text = ""
        refresh()
        open()
        if (blocked)
            answerField.forceActiveFocus()
    }
    function refresh() {
        ticket = backend.ticket(ticketId)
        kind = dispatcher.sessionKind(ticketId)
        if (hasRun)
            dispatcher.watch(ticketId)
    }
    onAboutToShow: page = "activity"
    onClosed: dispatcher.unwatch()
    function columnText(column) {
        switch (column) {
        case "backlog": return qsTr("Backlog")
        case "ready": return qsTr("Ready")
        case "in-progress": return ticket.running ? qsTr("Running") : qsTr("Queued")
        case "blocked": return qsTr("Blocked")
        case "in-review": return qsTr("In Review")
        case "done": return qsTr("Done Done")
        default: return ""
        }
    }
    function activityStateText(state) {
        switch (state) {
        case "connecting": return qsTr("Connecting…")
        case "live": return root.ticket.running ? qsTr("Live") : qsTr("Not running")
        case "empty": return ""
        default: return state
        }
    }
    function sendAnswer() {
        problem = backend.answer(ticketId, answerField.text)
        if (problem === "")
            close()
    }

    Connections {
        target: backend
        function onBoardChanged() { if (root.opened) root.refresh() }
    }

    background: Rectangle {
        color: theme.background
        border.color: Qt.alpha(theme.foreground, 0.2)
        radius: theme.radius
    }

    footer: DialogButtonBox {
        LayoutMirroring.enabled: root.rightToLeft
        background: Item {}
        Button {
            visible: root.kind === "watch"
            text: qsTr("Stop")
            flat: true
            Material.roundedScale: theme.radius
            Material.foreground: theme.colors.red
            onClicked: { dispatcher.stop(root.ticketId); root.close() }
        }
        Button {
            text: qsTr("Open on GitHub")
            flat: true
            Material.roundedScale: theme.radius
            onClicked: Qt.openUrlExternally(root.ticket.url)
        }
        Button {
            id: sessionButton
            objectName: "sessionButton"
            visible: root.kind !== "none"
            text: root.kind === "watch" ? qsTr("Open in terminal")
                : root.kind === "resume" ? qsTr("Open Claude session")
                : qsTr("Ask Claude about it")
            // The main action, unless the answer is. Not "highlighted":
            // in a button box Material draws that as it likes.
            readonly property bool primary: !root.blocked
            Material.roundedScale: theme.radius
            onClicked: {
                root.problem = dispatcher.openSession(root.ticketId)
                if (root.problem === "")
                    root.close()
            }
            contentItem: Label {
                text: sessionButton.text
                font: sessionButton.font
                color: sessionButton.primary ? theme.accentForeground : theme.accent
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                implicitHeight: 36
                implicitWidth: 120
                radius: Math.min(4, theme.radius)
                color: sessionButton.primary ? theme.accent : "transparent"
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 12
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Label {
                text: root.ticket.tag || ""
                font.family: "monospace"
                font.pixelSize: 12
                padding: 4
                leftPadding: 6
                rightPadding: 6
                color: theme.foreground
                background: Rectangle {
                    radius: Math.min(4, theme.radius)
                    color: Qt.alpha(theme.foreground, 0.1)
                }
            }
            Label {
                text: (root.ticket.repo || "") + "#" + (root.ticket.number || "")
                font.family: "monospace"
                font.pixelSize: 12
                color: theme.colors.muted
            }
            Item { Layout.fillWidth: true }
            Label {
                text: root.columnText(root.ticket.column)
                font.pixelSize: 12
                font.bold: true
                color: root.blocked ? theme.colors.red : root.ticket.running ? theme.colors.green : theme.colors.muted
            }
        }

        Label {
            Layout.fillWidth: true
            text: root.ticket.title || ""
            font.pixelSize: 20
            font.bold: true
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignLeft
        }

        Label {
            Layout.fillWidth: true
            visible: (root.ticket.step || "") !== "" && !root.blocked
            text: "▶ " + (root.ticket.step || "")
            color: root.ticket.running ? theme.colors.green : theme.colors.muted
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignLeft
        }

        Label {
            Layout.fillWidth: true
            visible: (root.ticket.pr || "") !== ""
            text: qsTr("Pull request: <a href=\"%1\">%1</a>").arg(root.ticket.pr || "")
            textFormat: Text.StyledText
            linkColor: theme.accent
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignLeft
            onLinkActivated: link => Qt.openUrlExternally(link)
        }

        // Claude's question, and the answer that sends the ticket back to the
        // top of the queue.
        Rectangle {
            Layout.fillWidth: true
            visible: root.blocked
            // A long question scrolls inside its box rather than pushing the
            // answer and the buttons out of the window. With activity below,
            // the box takes at most a little over half the room.
            Layout.fillHeight: true
            Layout.preferredHeight: questionColumn.implicitHeight + 24
            Layout.maximumHeight: root.hasRun ? Math.min(Layout.preferredHeight, root.availableHeight * 0.55)
                                              : Layout.preferredHeight
            Layout.minimumHeight: Math.min(Layout.preferredHeight, 230)
            radius: Math.min(6, theme.radius)
            color: Qt.alpha(theme.colors.red, 0.08)
            border.width: 1
            border.color: Qt.alpha(theme.colors.red, 0.4)
            ColumnLayout {
                id: questionColumn
                anchors.fill: parent
                anchors.margins: 12
                spacing: 8
                ScrollView {
                    id: questionScroll
                    objectName: "questionScroll"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.preferredHeight: questionText.implicitHeight
                    Layout.minimumHeight: 40
                    contentWidth: availableWidth
                    clip: true
                    // Always shown when the question is longer than its box,
                    // so it's clear there is more to read.
                    ScrollBar.vertical: ScrollBar {
                        parent: questionScroll
                        x: questionScroll.mirrored ? 0 : questionScroll.width - width
                        y: questionScroll.topPadding
                        height: questionScroll.availableHeight
                        policy: questionScroll.contentHeight > questionScroll.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
                    }
                    Label {
                        id: questionText
                        width: questionScroll.availableWidth - (questionScroll.contentHeight > questionScroll.height ? 12 : 0)
                        text: root.ticket.question || qsTr("Blocked, with no question recorded.")
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignLeft
                    }
                }
                TextArea {
                    id: answerField
                    objectName: "answerField"
                    Layout.fillWidth: true
                    Layout.minimumHeight: 80
                    Layout.maximumHeight: 160
                    placeholderText: qsTr("Your answer")
                    wrapMode: TextEdit.Wrap
                    Material.roundedScale: theme.radius
                    Keys.onPressed: event => {
                        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                                && (event.modifiers & Qt.ControlModifier)) {
                            root.sendAnswer()
                            event.accepted = true
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        Layout.fillWidth: true
                        text: root.problem !== "" ? root.problem
                                                  : qsTr("Goes on the issue as a comment; the ticket runs next.")
                        color: root.problem !== "" ? theme.colors.red : theme.colors.muted
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignLeft
                    }
                    Button {
                        id: answerButton
                        objectName: "answerButton"
                        text: qsTr("Answer and queue")
                        enabled: answerField.text.trim() !== ""
                        Material.roundedScale: theme.radius
                        onClicked: root.sendAnswer()
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Ctrl+Enter")
                        contentItem: Label {
                            text: answerButton.text
                            font: answerButton.font
                            color: theme.accentForeground
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            implicitHeight: 36
                            implicitWidth: 140
                            radius: Math.min(4, theme.radius)
                            color: theme.accent
                            opacity: answerButton.enabled ? 1 : 0.4
                        }
                    }
                }
            }
        }

        // Activity and the ticket's description, for a ticket that has run.
        RowLayout {
            Layout.fillWidth: true
            visible: root.hasRun
            spacing: 0
            Repeater {
                model: [{ key: "activity", text: qsTr("Activity") }, { key: "ticket", text: qsTr("Ticket") }]
                delegate: AbstractButton {
                    id: pageButton
                    required property var modelData
                    objectName: "page-" + modelData.key
                    readonly property bool current: root.page === modelData.key
                    focusPolicy: Qt.NoFocus
                    onClicked: root.page = modelData.key
                    leftPadding: 14
                    rightPadding: 14
                    topPadding: 5
                    bottomPadding: 5
                    contentItem: Label {
                        text: pageButton.modelData.text
                        font.pixelSize: 12
                        font.bold: pageButton.current
                        color: pageButton.current ? theme.foreground : Qt.alpha(theme.foreground, 0.6)
                    }
                    background: Rectangle {
                        color: pageButton.current ? Qt.alpha(theme.foreground, 0.12) : "transparent"
                        border.width: 1
                        border.color: Qt.alpha(theme.foreground, 0.15)
                        radius: Math.min(4, theme.radius)
                    }
                }
            }
            Item { Layout.fillWidth: true }
            Rectangle {
                visible: root.page === "activity" && dispatcher.activityState === "live" && root.ticket.running === true
                implicitWidth: 8
                implicitHeight: 8
                radius: 4
                color: theme.colors.green
                Layout.rightMargin: 6
                SequentialAnimation on opacity {
                    running: parent.visible
                    loops: Animation.Infinite
                    NumberAnimation { to: 0.3; duration: 800 }
                    NumberAnimation { to: 1; duration: 800 }
                }
            }
            Label {
                visible: root.page === "activity"
                text: root.activityStateText(dispatcher.activityState)
                font.pixelSize: 12
                color: dispatcher.activityState === "live" && root.ticket.running ? theme.colors.green
                     : ["connecting", "live", "empty"].indexOf(dispatcher.activityState) < 0 ? theme.colors.red
                     : theme.colors.muted
                elide: Text.ElideRight
                Layout.maximumWidth: 420
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: root.hasRun && root.page === "activity" ? 0 : 1

            // What Claude has done, following along at the bottom unless
            // scrolled up to read.
            ListView {
                id: activityList
                objectName: "activityList"
                clip: true
                spacing: 6
                model: dispatcher.activity
                boundsBehavior: Flickable.StopAtBounds
                property bool following: true
                onMovementEnded: following = atYEnd
                onCountChanged: if (following) Qt.callLater(positionViewAtEnd)
                ScrollBar.vertical: ScrollBar {}
                delegate: ActivityEntry {
                    required property var modelData
                    width: ListView.view.width - 12
                    entry: modelData
                }
                Label {
                    anchors.centerIn: parent
                    visible: activityList.count === 0
                    text: dispatcher.activityState === "connecting" ? qsTr("Reading the run from %1…").arg(root.ticket.runner || qsTr("the machine"))
                        : dispatcher.activityState === "empty" ? qsTr("Nothing has run on this ticket yet.")
                        : dispatcher.activityState === "live" ? qsTr("Waiting for Claude…")
                        : dispatcher.activityState
                    color: theme.colors.muted
                    wrapMode: Text.Wrap
                    width: Math.min(implicitWidth, activityList.width - 40)
                    horizontalAlignment: Text.AlignHCenter
                }
            }

            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredHeight: Math.min(bodyText.implicitHeight, 320)
                Layout.minimumHeight: 60
                contentWidth: availableWidth
                clip: true
                Label {
                    id: bodyText
                    width: parent.width
                    text: (root.ticket.body || "").trim() !== "" ? root.ticket.body : qsTr("No description.")
                    textFormat: (root.ticket.body || "").trim() !== "" ? Text.MarkdownText : Text.PlainText
                    color: (root.ticket.body || "").trim() !== "" ? theme.foreground : theme.colors.muted
                    wrapMode: Text.Wrap
                    linkColor: theme.accent
                    horizontalAlignment: Text.AlignLeft
                    onLinkActivated: link => Qt.openUrlExternally(link)
                }
            }
        }

        Label {
            Layout.fillWidth: true
            visible: root.kind === "none"
            text: qsTr("To work on it with Claude, pick a machine for this project in its settings (S).")
            color: theme.colors.muted
            font.pixelSize: 12
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignLeft
        }
        Label {
            Layout.fillWidth: true
            visible: root.problem !== "" && !root.blocked
            text: root.problem
            color: theme.colors.red
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignLeft
        }
    }
}
