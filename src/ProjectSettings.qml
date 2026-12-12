import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The current project's settings: its name, its repos and their tags, and
// removing it. Every change is saved as it is made.
Dialog {
    id: root
    anchors.centerIn: Overlay.overlay
    // Never taller than the window: the repo list gives up rows first.
    height: Math.min(implicitHeight, Overlay.overlay ? Overlay.overlay.height - 40 : implicitHeight)
    modal: true
    focus: true
    padding: 20
    title: qsTr("Project settings")
    closePolicy: backend.checkingRepos ? Popup.NoAutoClose : Popup.CloseOnEscape

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property var project: backend.projects[backend.currentProject] || { name: "" }
    readonly property var repoColors: [theme.colors.blue, theme.colors.magenta, theme.colors.cyan,
                                       theme.colors.orange, theme.colors.green, theme.colors.yellow]
    property string problem: ""
    property bool confirmingRemove: false

    signal machinesRequested()

    onAboutToShow: {
        problem = ""
        confirmingRemove = false
        nameField.text = project.name
        newRepos.text = ""
    }
    onOpened: newRepos.forceActiveFocus()

    function addRepos() {
        problem = backend.addRepos(newRepos.text)
    }
    Connections {
        target: backend
        function onReposAdded() { root.problem = ""; newRepos.text = "" }
        function onReposProblem(problem) { root.problem = problem }
    }

    background: Rectangle {
        color: theme.background
        border.color: Qt.alpha(theme.foreground, 0.2)
        radius: theme.radius
    }
    // Removing the project sits apart from Done, and asks once more.
    footer: Item {
        implicitHeight: footerRow.implicitHeight + 24
        RowLayout {
            id: footerRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            spacing: 8
            LayoutMirroring.enabled: root.rightToLeft
            LayoutMirroring.childrenInherit: true
            Button {
                objectName: "removeProjectButton"
                text: root.confirmingRemove ? qsTr("Remove") : qsTr("Remove project")
                flat: true
                focusPolicy: Qt.NoFocus
                Material.roundedScale: theme.radius
                Material.foreground: theme.colors.red
                onClicked: {
                    if (!root.confirmingRemove) {
                        root.confirmingRemove = true
                        return
                    }
                    backend.removeProject(backend.currentProject)
                    root.close()
                }
            }
            Label {
                Layout.fillWidth: true
                visible: root.confirmingRemove
                text: qsTr("Its issues and their state stay on GitHub, so adding the repos again brings the board back.")
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                font.pixelSize: 12
                color: theme.colors.muted
            }
            Item { Layout.fillWidth: true; visible: !root.confirmingRemove }
            Button {
                text: qsTr("Done")
                flat: true
                enabled: !backend.checkingRepos
                Material.roundedScale: theme.radius
                onClicked: root.close()
            }
        }
    }

    // When even that is too tall for the window, the whole dialog scrolls.
    ScrollView {
        id: scroller
        anchors.fill: parent
        implicitWidth: 560
        implicitHeight: content.implicitHeight
        contentWidth: availableWidth
        // A scroll bar given to a ScrollView is placed by hand.
        ScrollBar.vertical: ScrollBar {
            parent: scroller
            x: scroller.mirrored ? 0 : scroller.width - width
            y: scroller.topPadding
            height: scroller.availableHeight
            policy: scroller.contentHeight > scroller.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
        }

        ColumnLayout {
            id: content
            // Clear of the scroll bar when there is one.
            width: scroller.availableWidth - (scroller.contentHeight > scroller.height ? 14 : 0)
            spacing: 12
            LayoutMirroring.enabled: root.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField {
                id: nameField
                objectName: "projectNameField"
                Layout.fillWidth: true
                // Room for the floating label, which the scroll area would clip.
                Layout.topMargin: 8
                placeholderText: qsTr("Project name")
                Material.roundedScale: theme.radius
                onEditingFinished: root.problem = backend.renameProject(text)
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                Label {
                    text: qsTr("Runs on")
                    font.bold: true
                }
                ComboBox {
                    id: runnerField
                    objectName: "runnerField"
                    Layout.fillWidth: true
                    implicitHeight: 40
                    Material.roundedScale: theme.radius
                    model: [qsTr("No machine: tickets wait")].concat(runners.names)
                    currentIndex: Math.max(0, runners.names.indexOf(root.project.runner || "") + 1)
                    onActivated: index => backend.setProjectRunner(index === 0 ? "" : runners.names[index - 1])
                }
                Button {
                    text: runners.names.length === 0 ? qsTr("Add a machine") : qsTr("Machines")
                    flat: true
                    focusPolicy: Qt.NoFocus
                    Material.roundedScale: theme.radius
                    onClicked: root.machinesRequested()
                }
            }

            Label {
                text: qsTr("Repos")
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("The tag is the short name on each card. Removing a repo only takes it off this board: its issues stay on GitHub.")
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                font.pixelSize: 12
                color: theme.colors.muted
            }

            // A long list of repos scrolls, so the dialog always fits the window.
            ListView {
                id: repoList
                objectName: "repoList"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 5 * 38)
                clip: true
                interactive: contentHeight > height
                boundsBehavior: Flickable.StopAtBounds
                model: backend.repos
                ScrollBar.vertical: ScrollBar { policy: repoList.interactive ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff }
                delegate: RowLayout {
                    id: repoRow
                    required property var modelData
                    width: ListView.view.width
                    height: 38
                    spacing: 10
                    Rectangle {
                        implicitWidth: 8
                        implicitHeight: 8
                        radius: 4
                        color: root.repoColors[repoRow.modelData.index % root.repoColors.length]
                    }
                    Label {
                        Layout.fillWidth: true
                        text: repoRow.modelData.repo
                        font.family: "monospace"
                        font.pixelSize: 13
                        elide: Text.ElideMiddle
                        horizontalAlignment: Text.AlignLeft
                    }
                    // A compact field: Material's own floats its label and is too
                    // tall for a row.
                    TextField {
                        objectName: "tag-" + repoRow.modelData.repo
                        Layout.preferredWidth: 110
                        implicitHeight: 30
                        topPadding: 4
                        bottomPadding: 4
                        leftPadding: 8
                        rightPadding: 8
                        text: repoRow.modelData.tag
                        font.family: "monospace"
                        font.pixelSize: 12
                        Accessible.name: qsTr("Tag for %1").arg(repoRow.modelData.repo)
                        background: Rectangle {
                            radius: Math.min(4, theme.radius)
                            color: "transparent"
                            border.width: 1
                            border.color: parent.activeFocus ? theme.accent : Qt.alpha(theme.foreground, 0.2)
                        }
                        onEditingFinished: root.problem = backend.setRepoTag(repoRow.modelData.repo, text)
                    }
                    ToolButton {
                        objectName: "remove-" + repoRow.modelData.repo
                        text: "×"
                        font.pixelSize: 16
                        implicitHeight: 32
                        focusPolicy: Qt.NoFocus
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Take this repo off the board")
                        onClicked: backend.removeRepo(repoRow.modelData.repo)
                    }
                }
            }
            Label {
                visible: backend.repos.length === 0
                text: qsTr("No repos yet. Add one below.")
                color: theme.colors.muted
            }

            Label {
                Layout.topMargin: 8
                text: qsTr("Add repos")
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                text: qsTr("One per line, as owner/name or a GitHub address, with an optional tag after a space.")
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                font.pixelSize: 12
                color: theme.colors.muted
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                // One line to start with, growing with what's typed.
                ScrollView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(Math.max(44, newRepos.implicitHeight), 110)
                    TextArea {
                        id: newRepos
                        objectName: "newRepos"
                        Accessible.name: qsTr("Repos to add")
                        placeholderText: qsTr("owner/name")
                        font.family: "monospace"
                        Material.roundedScale: theme.radius
                    }
                }
                Button {
                    id: addButton
                    objectName: "addReposButton"
                    text: backend.checkingRepos ? qsTr("Checking repos…") : qsTr("Add repos")
                    enabled: !backend.checkingRepos && newRepos.text.trim() !== ""
                    highlighted: true
                    focusPolicy: Qt.NoFocus
                    Material.roundedScale: theme.radius
                    onClicked: root.addRepos()
                    contentItem: Label {
                        text: addButton.text
                        font: addButton.font
                        color: addButton.enabled ? theme.accentForeground : Qt.alpha(theme.foreground, 0.4)
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
            Label {
                Layout.fillWidth: true
                visible: root.problem !== ""
                text: root.problem
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                color: theme.colors.red
            }
        }
    }
}
