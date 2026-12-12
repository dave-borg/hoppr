import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The current project's settings: its name, its repos and their tags, and
// removing it. Every change is saved as it is made.
Dialog {
    id: root
    anchors.centerIn: Overlay.overlay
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
    footer: DialogButtonBox {
        LayoutMirroring.enabled: root.rightToLeft
        background: Item {}
        Button {
            text: qsTr("Done")
            flat: true
            enabled: !backend.checkingRepos
            Material.roundedScale: theme.radius
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
    }

    ColumnLayout {
        implicitWidth: 560
        spacing: 12
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true

        TextField {
            id: nameField
            objectName: "projectNameField"
            Layout.fillWidth: true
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
            Layout.preferredHeight: Math.min(contentHeight, 7 * 38)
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
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 76
            TextArea {
                id: newRepos
                objectName: "newRepos"
                Accessible.name: qsTr("Repos to add")
                font.family: "monospace"
                Material.roundedScale: theme.radius
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                visible: root.problem !== ""
                text: root.problem
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                color: theme.colors.red
            }
            Item { Layout.fillWidth: true; visible: root.problem === "" }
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

        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: 8
            implicitHeight: 1
            color: Qt.alpha(theme.foreground, 0.1)
        }
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: root.confirmingRemove
                      ? qsTr("Remove %1 from Hoppr? Its issues and their state stay on GitHub, so adding the repos again brings the board back.").arg(root.project.name)
                      : qsTr("Remove this project from Hoppr.")
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignLeft
                font.pixelSize: 12
                color: theme.colors.muted
            }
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
        }
    }
}
