import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1440
    height: 860
    minimumWidth: 800
    minimumHeight: 520
    visible: true
    title: "Hoppr"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property bool hasProjects: backend.projects.length > 0
    readonly property bool typing: addProject.opened || addColumn.opened || settings.opened || machines.opened
                                   || ticketDialog.opened
    readonly property Item cardLayer: dragLayer
    // The current project's queue: whether it runs, and what it's doing.
    readonly property var run: dispatcher.projects[backend.currentProject] || ({})

    function openTicket(id) { ticketDialog.show(id) }
    function runText(run) {
        switch (run.state) {
        case "no-machine": return qsTr("No machine: pick one in settings (S)")
        case "unreachable": return qsTr("Can't reach %1: %2").arg(run.machine).arg(run.detail)
        case "starting": return qsTr("Starting: %1").arg(run.title)
        case "running": return qsTr("Running on %1: %2").arg(run.machine).arg(run.title)
        case "idle": return qsTr("Queue empty")
        case "waiting": return qsTr("Waiting for your answers")
        default: return run.detail ? run.detail : qsTr("Paused")
        }
    }
    readonly property color line: Qt.alpha(theme.foreground, 0.09)
    readonly property color raised: Qt.tint(theme.background, Qt.alpha(theme.foreground, 0.03))
    readonly property var repoColors: [theme.colors.blue, theme.colors.magenta, theme.colors.cyan,
                                       theme.colors.orange, theme.colors.green, theme.colors.yellow]

    function columnTitle(key) {
        switch (key) {
        case "backlog": return qsTr("Backlog")
        case "ready": return qsTr("Ready")
        case "in-progress": return qsTr("In Progress")
        case "blocked": return qsTr("Blocked")
        case "in-review": return qsTr("In Review")
        default: return qsTr("Done Done")
        }
    }
    // Takes the language so the time is written again in a new one.
    function syncText(language, loading, writes, synced) {
        if (loading)
            return qsTr("Reading GitHub…")
        if (writes > 0)
            return qsTr("Saving to GitHub…")
        if (!synced || isNaN(synced.getTime()))
            return ""
        return qsTr("Synced %1").arg(synced.toLocaleTimeString(Qt.locale(language), Locale.ShortFormat))
    }
    function columnHint(key) {
        switch (key) {
        case "backlog": return qsTr("rough ideas")
        case "ready": return qsTr("specced, not queued")
        case "in-progress": return qsTr("the queue: top runs next")
        case "blocked": return qsTr("waiting on you")
        case "in-review": return qsTr("pushed, reviewed, green")
        default: return qsTr("closed in the last two weeks")
        }
    }

    Shortcut { sequence: "?"; enabled: !win.typing; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: !win.typing; onActivated: Qt.quit() }
    Shortcut { sequence: "N"; enabled: !win.typing; onActivated: addProject.open() }
    Shortcut { sequence: "R"; enabled: !win.typing; onActivated: backend.refresh() }
    Shortcut { sequence: "S"; enabled: !win.typing && win.hasProjects; onActivated: settings.open() }
    Shortcut { sequence: "M"; enabled: !win.typing; onActivated: machines.open() }
    Shortcut {
        sequence: "Space"
        enabled: !win.typing && win.hasProjects
        onActivated: dispatcher.setDispatching(backend.currentProject, !win.run.dispatching)
    }
    Shortcut {
        sequence: "P"
        enabled: !win.typing && win.hasProjects
        onActivated: backend.view = backend.view === "flow" ? "plan" : "flow"
    }
    Shortcut {
        sequence: "L"
        enabled: !win.typing && win.hasProjects && backend.view === "plan"
        onActivated: addColumn.open()
    }
    Instantiator {
        model: 9
        delegate: Shortcut {
            required property int index
            sequence: String(index + 1)
            enabled: !win.typing && index < backend.projects.length
            onActivated: backend.currentProject = index
        }
    }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // The title bar: the projects as tabs, and how fresh the board is.
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 48
                color: win.raised

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 16
                    anchors.rightMargin: 12
                    spacing: 4

                    Label {
                        text: "hoppr"
                        font.family: "monospace"
                        font.pixelSize: 16
                        font.bold: true
                        color: theme.accent
                        Layout.rightMargin: 16
                    }

                    Repeater {
                        model: backend.projects
                        delegate: AbstractButton {
                            id: tab
                            required property var modelData
                            required property int index
                            objectName: "projectTab" + index
                            readonly property bool current: index === backend.currentProject
                            Layout.fillHeight: true
                            focusPolicy: Qt.NoFocus
                            onClicked: backend.currentProject = index
                            onDoubleClicked: settings.open()
                            ToolTip.visible: hovered && tab.current
                            ToolTip.delay: 800
                            ToolTip.text: qsTr("Double-click for project settings")
                            leftPadding: 14
                            rightPadding: 14
                            contentItem: RowLayout {
                                spacing: 8
                                Rectangle {
                                    implicitWidth: 7
                                    implicitHeight: 7
                                    radius: 4
                                    color: tab.modelData.queued > 0 ? theme.colors.green : "transparent"
                                    border.width: 1
                                    border.color: tab.modelData.queued > 0 ? theme.colors.green : theme.colors.muted
                                }
                                Label {
                                    text: tab.modelData.name
                                    font.pixelSize: 13
                                    font.bold: tab.current
                                    color: tab.current ? theme.foreground : Qt.alpha(theme.foreground, 0.65)
                                }
                                Label {
                                    visible: tab.modelData.blocked > 0
                                    text: tab.modelData.blocked
                                    font.pixelSize: 10
                                    font.bold: true
                                    color: theme.background
                                    leftPadding: 6
                                    rightPadding: 6
                                    background: Rectangle { radius: 8; color: theme.colors.red }
                                }
                            }
                            background: Rectangle {
                                color: tab.hovered ? Qt.alpha(theme.foreground, 0.05) : "transparent"
                                Rectangle {
                                    anchors.bottom: parent.bottom
                                    width: parent.width
                                    height: 2
                                    color: tab.current ? theme.accent : "transparent"
                                }
                            }
                        }
                    }
                    ToolButton {
                        text: "+"
                        font.pixelSize: 18
                        focusPolicy: Qt.NoFocus
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("New project (N)")
                        onClicked: addProject.open()
                    }

                    Item { Layout.fillWidth: true; visible: !win.hasProjects }

                    Label {
                        objectName: "runStatus"
                        // Takes the title bar's spare room, and gives it up
                        // first when the window is narrow.
                        Layout.fillWidth: true
                        Layout.minimumWidth: 40
                        Layout.leftMargin: 16
                        horizontalAlignment: Text.AlignRight
                        visible: win.hasProjects
                        text: win.runText(win.run)
                        elide: Text.ElideRight
                        font.pixelSize: 12
                        color: win.run.state === "unreachable" ? theme.colors.red
                             : win.run.state === "running" ? theme.colors.green : theme.colors.muted
                        ToolTip.visible: runHover.hovered && truncated
                        ToolTip.text: text
                        HoverHandler { id: runHover }
                    }
                    Button {
                        id: runButton
                        objectName: "runButton"
                        visible: win.hasProjects
                        Layout.rightMargin: 8
                        text: win.run.dispatching ? qsTr("Pause") : qsTr("Run queue")
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        ToolTip.visible: hovered
                        ToolTip.text: win.run.dispatching
                                      ? qsTr("Start no new tickets. The running one finishes. (Space)")
                                      : qsTr("Run the In Progress queue on this project's machine, one ticket at a time (Space)")
                        onClicked: dispatcher.setDispatching(backend.currentProject, !win.run.dispatching)
                        contentItem: Label {
                            text: runButton.text
                            font: runButton.font
                            color: win.run.dispatching ? theme.foreground : theme.accentForeground
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            implicitHeight: 34
                            implicitWidth: 100
                            radius: Math.min(4, theme.radius)
                            color: win.run.dispatching ? Qt.alpha(theme.foreground, 0.08) : theme.accent
                        }
                    }
                    Button {
                        objectName: "machinesButton"
                        text: qsTr("Machines")
                        flat: true
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Runner machines (M)")
                        onClicked: machines.open()
                    }

                    Label {
                        visible: win.hasProjects
                        text: win.syncText(translator.language, backend.loading, backend.pendingWrites, backend.lastSynced)
                        font.pixelSize: 12
                        color: theme.colors.muted
                    }
                    ToolButton {
                        visible: win.hasProjects
                        text: "↻"
                        font.pixelSize: 16
                        enabled: !backend.loading
                        focusPolicy: Qt.NoFocus
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Read GitHub again (R)")
                        onClicked: backend.refresh()
                    }
                }
                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: win.line }
            }

            // The toolbar: which board, which repos, which label.
            Item {
                Layout.fillWidth: true
                visible: win.hasProjects
                implicitHeight: toolbar.implicitHeight + 20

                RowLayout {
                    id: toolbar
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 16
                    anchors.rightMargin: 16
                    spacing: 8

                    Row {
                        Layout.rightMargin: 8
                        Repeater {
                            model: [{ key: "flow", text: qsTr("Flow") }, { key: "plan", text: qsTr("Plan") }]
                            delegate: AbstractButton {
                                id: viewButton
                                required property var modelData
                                objectName: "view-" + modelData.key
                                readonly property bool current: backend.view === modelData.key
                                focusPolicy: Qt.NoFocus
                                onClicked: backend.view = modelData.key
                                leftPadding: 14
                                rightPadding: 14
                                topPadding: 5
                                bottomPadding: 5
                                contentItem: Label {
                                    text: viewButton.modelData.text
                                    font.pixelSize: 12
                                    font.bold: viewButton.current
                                    color: viewButton.current ? theme.foreground : Qt.alpha(theme.foreground, 0.6)
                                }
                                background: Rectangle {
                                    color: viewButton.current ? Qt.alpha(theme.foreground, 0.12) : "transparent"
                                    border.width: 1
                                    border.color: Qt.alpha(theme.foreground, 0.15)
                                    radius: Math.min(4, theme.radius)
                                }
                            }
                        }
                    }

                    // The repo chips take what room is left, and scroll
                    // sideways when there are more than fit.
                    Flickable {
                        id: chipScroll
                        objectName: "repoChips"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 60
                        implicitHeight: chipRow.implicitHeight
                        contentWidth: chipRow.implicitWidth
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        interactive: contentWidth > width
                        flickableDirection: Flickable.HorizontalFlick

                        Row {
                            id: chipRow
                            spacing: 8
                            Repeater {
                                model: backend.repos
                                delegate: AbstractButton {
                                    id: repoChip
                                    required property var modelData
                                    readonly property color tint: win.repoColors[modelData.index % win.repoColors.length]
                                    focusPolicy: Qt.NoFocus
                                    onClicked: backend.toggleRepo(modelData.repo)
                                    opacity: modelData.shown ? 1 : 0.4
                                    ToolTip.visible: hovered
                                    ToolTip.text: modelData.repo
                                    leftPadding: 8
                                    rightPadding: 8
                                    topPadding: 3
                                    bottomPadding: 3
                                    contentItem: Label {
                                        text: "● " + repoChip.modelData.tag + "  " + repoChip.modelData.open
                                        font.family: "monospace"
                                        font.pixelSize: 11
                                        color: repoChip.tint
                                    }
                                    background: Rectangle {
                                        radius: Math.min(4, theme.radius)
                                        color: Qt.alpha(repoChip.tint, repoChip.modelData.shown ? 0.14 : 0.04)
                                    }
                                }
                            }
                        }

                        // Fades out the edge where chips go on past it.
                        Rectangle {
                            x: chipScroll.contentX + chipScroll.width - width
                            width: 32
                            height: chipScroll.height
                            visible: chipScroll.contentX + chipScroll.width < chipScroll.contentWidth - 1
                            gradient: Gradient {
                                orientation: Gradient.Horizontal
                                GradientStop { position: 0; color: Qt.alpha(theme.background, 0) }
                                GradientStop { position: 1; color: theme.background }
                            }
                        }
                    }

                    Label {
                        text: backend.view === "flow" ? qsTr("Label") : qsTr("Columns")
                        visible: backend.view === "flow" || backend.labelSets.length > 1
                        font.pixelSize: 12
                        color: theme.colors.muted
                    }
                    ComboBox {
                        objectName: "labelFilter"
                        visible: backend.view === "flow"
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        implicitWidth: 180
                        implicitHeight: 34
                        font.pixelSize: 12
                        model: [qsTr("All labels")].concat(backend.labels.map(l => l.name))
                        currentIndex: Math.max(0, backend.labels.findIndex(l => l.name === backend.labelFilter) + 1)
                        onActivated: index => backend.labelFilter = index === 0 ? "" : backend.labels[index - 1].name
                    }
                    ComboBox {
                        visible: backend.view === "plan" && backend.labelSets.length > 1
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        implicitWidth: 180
                        implicitHeight: 34
                        font.pixelSize: 12
                        model: backend.labelSets
                        currentIndex: backend.currentLabelSet
                        onActivated: index => backend.currentLabelSet = index
                    }
                    Button {
                        visible: backend.view === "plan"
                        text: qsTr("Add column")
                        flat: true
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        onClicked: addColumn.open()
                    }
                    ToolButton {
                        objectName: "settingsButton"
                        focusPolicy: Qt.NoFocus
                        Accessible.name: qsTr("Project settings")
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Project settings (S)")
                        onClicked: settings.open()
                        contentItem: Label {
                            text: "⚙"
                            font.pixelSize: 18
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }

            // A problem with GitHub is said in the window, never swallowed.
            Rectangle {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Layout.bottomMargin: 8
                visible: backend.error !== ""
                implicitHeight: errorRow.implicitHeight + 16
                radius: Math.min(6, theme.radius)
                color: Qt.alpha(theme.colors.red, 0.12)
                border.width: 1
                border.color: Qt.alpha(theme.colors.red, 0.5)
                RowLayout {
                    id: errorRow
                    anchors.fill: parent
                    anchors.margins: 8
                    anchors.leftMargin: 12
                    Label {
                        objectName: "error"
                        Layout.fillWidth: true
                        text: backend.error
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                    }
                    ToolButton {
                        text: "×"
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.dismissError()
                    }
                }
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: !win.hasProjects ? 2 : backend.view === "flow" ? 0 : 1

                // Flow: where each ticket is in the work.
                Item {
                    Flickable {
                        id: flowScroll
                        anchors.fill: parent
                        anchors.margins: 16
                        anchors.topMargin: 4
                        // Six columns fit a window down to about 1200 pixels;
                        // below that the board scrolls, and says so.
                        contentWidth: Math.max(width, 6 * 186 + 5 * 12)
                        contentHeight: height
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        interactive: contentWidth > width
                        // Shown whenever there's more board than fits, so a cut-off
                        // column reads as "scroll", not as broken.
                        ScrollBar.horizontal: ScrollBar {
                            policy: flowScroll.contentWidth > flowScroll.width ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
                        }

                        Row {
                            height: flowScroll.height
                            spacing: 12
                            Repeater {
                                model: backend.columns
                                delegate: BoardColumn {
                                    required property var modelData
                                    objectName: "column-" + modelData.key
                                    width: (flowScroll.contentWidth - 5 * 12) / 6
                                    height: flowScroll.height
                                    title: win.columnTitle(modelData.key)
                                    hint: win.columnHint(modelData.key)
                                    titleColor: modelData.key === "blocked" ? theme.colors.red : theme.foreground
                                    ordered: modelData.key === "in-progress"
                                    tickets: modelData.tickets
                                    dragLayer: win.cardLayer
                                    onDropped: (ticketId, fromLabel, beforeId) => backend.moveTicket(ticketId, modelData.key, beforeId)
                                    onAskRequested: dispatcher.openColumnSession(title, hint, ordered, tickets.map(t => t.id))
                                }
                            }
                        }
                    }
                }

                // Plan: which label each ticket carries, one column per label.
                Item {
                    Flickable {
                        id: planScroll
                        anchors.fill: parent
                        anchors.margins: 16
                        anchors.topMargin: 4
                        readonly property int count: backend.planColumns.length
                        contentWidth: Math.max(width, count * 208)
                        contentHeight: height
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        interactive: contentWidth > width
                        // Shown whenever there's more board than fits, so a cut-off
                        // column reads as "scroll", not as broken.
                        ScrollBar.horizontal: ScrollBar {
                            policy: planScroll.contentWidth > planScroll.width ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
                        }

                        Row {
                            height: planScroll.height
                            spacing: 12
                            Repeater {
                                model: backend.planColumns
                                delegate: BoardColumn {
                                    required property var modelData
                                    objectName: "plan-" + (modelData.label || "none")
                                    width: Math.min(340, (planScroll.contentWidth - (planScroll.count - 1) * 12) / planScroll.count)
                                    height: planScroll.height
                                    chip: modelData.label !== ""
                                    title: modelData.label !== "" ? modelData.label : qsTr("Not planned")
                                    // Shown only on "Not planned"; a label column's hint tells
                                    // Claude what the column is when asked about it.
                                    hint: modelData.label !== "" ? qsTr("tickets labelled %1").arg(modelData.label)
                                                                 : qsTr("no label from this set")
                                    titleColor: modelData.label !== "" ? modelData.color : Qt.alpha(theme.foreground, 0.7)
                                    done: modelData.done
                                    total: modelData.total
                                    label: modelData.label
                                    showStatus: true
                                    removable: modelData.label !== ""
                                    tickets: modelData.tickets
                                    dragLayer: win.cardLayer
                                    onDropped: (ticketId, fromLabel, beforeId) => backend.planMove(ticketId, fromLabel, modelData.label)
                                    onRemoveRequested: backend.removePlanColumn(modelData.label)
                                    onAskRequested: dispatcher.openColumnSession(title, hint, false, tickets.map(t => t.id))
                                }
                            }
                        }
                    }
                    Label {
                        anchors.centerIn: parent
                        anchors.horizontalCenterOffset: 140
                        visible: backend.planColumns.length <= 1
                        horizontalAlignment: Text.AlignHCenter
                        text: qsTr("Plan with your GitHub labels: v1, v2, launch…\nPress L to add a label as a column, then drag tickets into it.")
                        color: theme.colors.muted
                        lineHeight: 1.4
                    }
                }

                // No projects yet.
                Item {
                    ColumnLayout {
                        anchors.centerIn: parent
                        spacing: 16
                        Label {
                            Layout.alignment: Qt.AlignHCenter
                            text: qsTr("No projects yet")
                            font.pixelSize: 24
                            font.bold: true
                        }
                        Label {
                            Layout.alignment: Qt.AlignHCenter
                            Layout.maximumWidth: 440
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            text: qsTr("A project is one board that pulls issues from one or more GitHub repos.")
                            color: theme.colors.muted
                        }
                        Button {
                            id: firstProject
                            objectName: "firstProject"
                            Layout.alignment: Qt.AlignHCenter
                            text: qsTr("Add a project (N)")
                            highlighted: true
                            focusPolicy: Qt.NoFocus
                            Material.roundedScale: theme.radius
                            onClicked: addProject.open()
                            contentItem: Label {
                                text: firstProject.text
                                font: firstProject.font
                                color: theme.accentForeground
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                    }
                }
            }
        }

        // A card being dragged is lifted here, above every column.
        Item {
            id: dragLayer
            anchors.fill: parent
        }
    }

    Dialog {
        id: addProject
        objectName: "addProject"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("New project")
        padding: 20
        property string problem: ""
        onOpened: projectName.forceActiveFocus()
        onAboutToShow: { problem = ""; projectName.text = ""; projectRepos.text = "" }
        background: Rectangle {
            color: theme.background
            border.color: Qt.alpha(theme.foreground, 0.2)
            radius: theme.radius
        }
        // Adding checks each repo with GitHub first, so the dialog stays open
        // until the project is really added, and says why when it isn't.
        function submit() {
            problem = backend.addProject(projectName.text, projectRepos.text)
        }
        Connections {
            target: backend
            function onProjectAdded() { addProject.problem = ""; addProject.close() }
            function onProjectProblem(problem) { addProject.problem = problem }
        }
        footer: DialogButtonBox {
            LayoutMirroring.enabled: win.rightToLeft
            background: Item {}
            Button {
                text: qsTr("Cancel")
                flat: true
                enabled: !backend.checkingRepos
                Material.roundedScale: theme.radius
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
            Button {
                id: addProjectButton
                objectName: "addProjectButton"
                text: backend.checkingRepos ? qsTr("Checking repos…") : qsTr("Add project")
                enabled: !backend.checkingRepos
                highlighted: true
                Material.roundedScale: theme.radius
                // Not an accept role: that would close the dialog before the
                // repos are checked.
                onClicked: addProject.submit()
                contentItem: Label {
                    text: addProjectButton.text
                    font: addProjectButton.font
                    color: theme.accentForeground
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
        onRejected: problem = ""
        closePolicy: backend.checkingRepos ? Popup.NoAutoClose : Popup.CloseOnEscape

        ColumnLayout {
            implicitWidth: 460
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField {
                id: projectName
                objectName: "projectName"
                Layout.fillWidth: true
                placeholderText: qsTr("Project name")
                Material.roundedScale: theme.radius
                onAccepted: projectRepos.forceActiveFocus()
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("Repos, one per line, as owner/name. Add a short tag after a space to name it on cards.")
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: theme.colors.muted
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 140
                TextArea {
                    id: projectRepos
                    objectName: "projectRepos"
                    placeholderText: "alcove/alcove-api\nalcove/alcove-web web"
                    font.family: "monospace"
                    Material.roundedScale: theme.radius
                }
            }
            Label {
                Layout.fillWidth: true
                visible: addProject.problem !== ""
                objectName: "projectProblem"
                text: addProject.problem
                wrapMode: Text.Wrap
                color: theme.colors.red
            }
        }
    }

    Dialog {
        id: addColumn
        objectName: "addColumn"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        title: qsTr("Add a label as a column")
        padding: 20
        property string problem: ""
        function add(name) {
            problem = backend.addPlanColumn(name)
            if (problem === "")
                close()
        }
        onOpened: { problem = ""; columnLabel.text = ""; columnLabel.forceActiveFocus() }
        background: Rectangle {
            color: theme.background
            border.color: Qt.alpha(theme.foreground, 0.2)
            radius: theme.radius
        }

        ColumnLayout {
            implicitWidth: 440
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField {
                id: columnLabel
                objectName: "columnLabel"
                Layout.fillWidth: true
                placeholderText: qsTr("Label, new or existing")
                Material.roundedScale: theme.radius
                onAccepted: addColumn.add(text)
            }
            Label {
                Layout.fillWidth: true
                visible: backend.labels.length > 0
                text: qsTr("Or pick one your tickets already use:")
                font.pixelSize: 12
                color: theme.colors.muted
            }
            Flow {
                Layout.fillWidth: true
                spacing: 6
                Repeater {
                    model: backend.labels
                    delegate: AbstractButton {
                        id: pick
                        required property var modelData
                        focusPolicy: Qt.NoFocus
                        onClicked: addColumn.add(modelData.name)
                        leftPadding: 8
                        rightPadding: 8
                        topPadding: 3
                        bottomPadding: 3
                        contentItem: Label {
                            text: pick.modelData.name
                            font.family: "monospace"
                            font.pixelSize: 12
                        }
                        background: Rectangle {
                            radius: 10
                            color: pick.hovered ? Qt.alpha(pick.modelData.color, 0.25) : "transparent"
                            border.width: 1
                            border.color: pick.modelData.color
                        }
                    }
                }
            }
            Label {
                Layout.fillWidth: true
                visible: addColumn.problem !== ""
                text: addColumn.problem
                wrapMode: Text.Wrap
                color: theme.colors.red
            }
        }
    }

    ProjectSettings {
        id: settings
        objectName: "projectSettings"
        onMachinesRequested: { close(); machines.open() }
    }

    MachinesDialog {
        id: machines
        objectName: "machinesDialog"
    }

    TicketDialog {
        id: ticketDialog
        objectName: "ticketDialog"
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "1–9", action: qsTr("Switch project") },
                    { keys: "P", action: qsTr("Switch between Flow and Plan") },
                    { keys: "N", action: qsTr("New project") },
                    { keys: "S", action: qsTr("Project settings: repos, tags, name") },
                    { keys: "M", action: qsTr("Runner machines") },
                    { keys: "Space", action: qsTr("Run or pause the project's queue") },
                    { keys: "L", action: qsTr("Add a label column to the plan") },
                    { keys: "R", action: qsTr("Read GitHub again") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 64
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: modelData.action }
                }
            }
            Label {
                Layout.topMargin: 12
                text: qsTr("Log: %1").arg(backend.logPath)
                font.pixelSize: 11
                color: theme.colors.muted
            }
        }
    }
}
