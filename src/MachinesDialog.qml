import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The runner machines, shared by every project: what each one is, whether
// it's ready to run tickets, and how to fix what isn't.
Dialog {
    id: root
    anchors.centerIn: Overlay.overlay
    width: Math.min(760, Overlay.overlay ? Overlay.overlay.width - 40 : 760)
    height: Math.min(implicitHeight, Overlay.overlay ? Overlay.overlay.height - 40 : 720)
    modal: true
    focus: true
    padding: 20
    title: editing ? (originalName === "" ? qsTr("Add a machine") : qsTr("Edit %1").arg(originalName))
                   : qsTr("Runner machines")

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    property bool editing: false
    property string originalName: ""
    property string problem: ""
    property bool hasPassphrase: false

    onAboutToShow: { editing = false; problem = "" }
    // Checking is one short command per machine over a shared connection,
    // so the list is always current when it opens.
    onOpened: runners.names.forEach(name => runners.check(name))

    function edit(machine) {
        problem = ""
        originalName = machine ? machine.name : ""
        nameField.text = machine ? machine.name : ""
        hostField.text = machine ? machine.host : ""
        userField.text = machine ? machine.user : ""
        portField.text = machine && machine.port > 0 ? String(machine.port) : ""
        workspaceField.text = machine ? machine.workspace : "~/dev/hoppr"
        pathField.text = machine ? machine.extraPath : ""
        const keys = runners.keyFiles()
        keyField.model = keys
        const useFile = machine ? machine.keyMode === "file" : keys.length > 0
        fileMode.checked = useFile
        agentMode.checked = !useFile
        keyField.editText = machine && machine.keyPath !== "" ? machine.keyPath : (keys[0] || "~/.ssh/id_ed25519")
        passphraseField.text = ""
        hasPassphrase = machine ? machine.hasPassphrase : false
        editing = true
        nameField.forceActiveFocus()
    }
    function save() {
        problem = runners.saveMachine({
            name: nameField.text, host: hostField.text, user: userField.text,
            port: parseInt(portField.text) || 0,
            keyMode: fileMode.checked ? "file" : "agent", keyPath: keyField.editText,
            workspace: workspaceField.text, extraPath: pathField.text
        }, originalName, passphraseField.text)
        if (problem === "")
            editing = false
    }
    function stateColor(state) {
        return state === "ok" ? theme.colors.green : state === "warn" ? theme.colors.yellow : theme.colors.red
    }
    function summaryText(summary) {
        switch (summary) {
        case "ready": return qsTr("Ready")
        case "problems": return qsTr("Needs setup")
        case "unreachable": return qsTr("Can't connect")
        case "checking": return qsTr("Checking…")
        default: return qsTr("Not checked")
        }
    }
    function summaryColor(summary) {
        return summary === "ready" ? theme.colors.green
             : summary === "problems" ? theme.colors.yellow
             : summary === "unreachable" ? theme.colors.red : theme.colors.muted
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
            visible: root.editing
            text: qsTr("Cancel")
            flat: true
            Material.roundedScale: theme.radius
            onClicked: root.editing = false
        }
        Button {
            id: primary
            objectName: "machinesPrimary"
            text: root.editing ? qsTr("Save and check") : qsTr("Add machine")
            highlighted: true
            Material.roundedScale: theme.radius
            onClicked: root.editing ? root.save() : root.edit(null)
            contentItem: Label {
                text: primary.text
                font: primary.font
                color: theme.accentForeground
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            // Drawn here: in a dialog's button box, Material greys a
            // highlighted button as if it were disabled.
            background: Rectangle {
                implicitHeight: 36
                implicitWidth: 120
                radius: Math.min(4, theme.radius)
                color: primary.down ? Qt.darker(theme.accent, 1.15) : theme.accent
            }
        }
        Button {
            visible: !root.editing
            text: qsTr("Done")
            flat: true
            Material.roundedScale: theme.radius
            onClicked: root.close()
        }
    }

    StackLayout {
        anchors.fill: parent
        currentIndex: root.editing ? 1 : 0
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true
        implicitHeight: currentIndex === 0 ? list.implicitHeight : editor.implicitHeight

        // The machines and their checks.
        Item {
            implicitHeight: list.implicitHeight
            ScrollView {
                anchors.fill: parent
                contentWidth: availableWidth
                ColumnLayout {
                    id: list
                    width: parent.width
                    spacing: 12

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Machines are shared by every project; each project picks one in its settings. A machine runs one ticket per project at a time.")
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignLeft
                        font.pixelSize: 12
                        color: theme.colors.muted
                    }
                    Label {
                        visible: runners.machines.length === 0
                        Layout.topMargin: 24
                        Layout.bottomMargin: 24
                        Layout.alignment: Qt.AlignHCenter
                        text: qsTr("No machines yet. Add a Mac mini, or any machine you can ssh to.")
                        color: theme.colors.muted
                    }

                    Repeater {
                        model: runners.machines
                        delegate: Rectangle {
                            id: card
                            required property var modelData
                            Layout.fillWidth: true
                            implicitHeight: cardColumn.implicitHeight + 24
                            radius: Math.min(8, theme.radius)
                            color: Qt.alpha(theme.foreground, 0.03)
                            border.width: 1
                            border.color: Qt.alpha(theme.foreground, 0.1)

                            ColumnLayout {
                                id: cardColumn
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.margins: 12
                                spacing: 8

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 10
                                    Rectangle {
                                        implicitWidth: 9
                                        implicitHeight: 9
                                        radius: 5
                                        color: root.summaryColor(card.modelData.summary)
                                    }
                                    Label {
                                        text: card.modelData.name
                                        font.bold: true
                                        font.pixelSize: 15
                                    }
                                    Label {
                                        text: card.modelData.destination
                                        font.family: "monospace"
                                        font.pixelSize: 12
                                        color: theme.colors.muted
                                    }
                                    Label {
                                        text: root.summaryText(card.modelData.summary)
                                        font.pixelSize: 12
                                        color: root.summaryColor(card.modelData.summary)
                                    }
                                    Item { Layout.fillWidth: true }
                                    Button {
                                        text: qsTr("Check")
                                        flat: true
                                        enabled: card.modelData.summary !== "checking"
                                        focusPolicy: Qt.NoFocus
                                        Material.roundedScale: theme.radius
                                        onClicked: runners.check(card.modelData.name)
                                    }
                                    Button {
                                        text: qsTr("Terminal")
                                        flat: true
                                        focusPolicy: Qt.NoFocus
                                        Material.roundedScale: theme.radius
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Open a terminal on this machine")
                                        onClicked: runners.openTerminal(card.modelData.name, "")
                                    }
                                    Button {
                                        text: qsTr("Edit")
                                        flat: true
                                        focusPolicy: Qt.NoFocus
                                        Material.roundedScale: theme.radius
                                        onClicked: root.edit(card.modelData)
                                    }
                                    ToolButton {
                                        text: "×"
                                        font.pixelSize: 16
                                        focusPolicy: Qt.NoFocus
                                        ToolTip.visible: hovered
                                        ToolTip.text: qsTr("Remove this machine")
                                        onClicked: runners.removeMachine(card.modelData.name)
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: (card.modelData.keyMode === "file"
                                           ? qsTr("Key %1").arg(card.modelData.keyPath)
                                             + (card.modelData.hasPassphrase ? qsTr(", passphrase in keyring") : "")
                                           : qsTr("ssh agent and config"))
                                          + "  ·  " + qsTr("Workspace %1").arg(card.modelData.workspace)
                                    font.family: "monospace"
                                    font.pixelSize: 11
                                    color: theme.colors.muted
                                    elide: Text.ElideRight
                                    horizontalAlignment: Text.AlignLeft
                                }
                                Label {
                                    Layout.fillWidth: true
                                    visible: card.modelData.error !== ""
                                    text: card.modelData.error
                                    wrapMode: Text.Wrap
                                    horizontalAlignment: Text.AlignLeft
                                    color: theme.colors.red
                                    font.pixelSize: 12
                                }

                                Repeater {
                                    model: card.modelData.checks
                                    delegate: ColumnLayout {
                                        id: checkRow
                                        required property var modelData
                                        Layout.fillWidth: true
                                        spacing: 4
                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 8
                                            Label {
                                                Layout.preferredWidth: 16
                                                text: checkRow.modelData.state === "ok" ? "✓" : checkRow.modelData.state === "warn" ? "!" : "✗"
                                                color: root.stateColor(checkRow.modelData.state)
                                                font.bold: true
                                            }
                                            Label {
                                                Layout.preferredWidth: 130
                                                text: checkRow.modelData.label
                                                font.pixelSize: 13
                                            }
                                            Label {
                                                Layout.fillWidth: true
                                                text: checkRow.modelData.detail
                                                font.pixelSize: 12
                                                color: checkRow.modelData.state === "ok" ? theme.colors.muted : theme.foreground
                                                wrapMode: Text.Wrap
                                                horizontalAlignment: Text.AlignLeft
                                            }
                                        }
                                        // A fix is run in a terminal on the machine, where
                                        // the user sees it and answers any questions.
                                        RowLayout {
                                            Layout.fillWidth: true
                                            Layout.leftMargin: 24
                                            visible: checkRow.modelData.fix !== ""
                                            spacing: 8
                                            Label {
                                                Layout.fillWidth: true
                                                text: checkRow.modelData.fix
                                                font.family: "monospace"
                                                font.pixelSize: 11
                                                elide: Text.ElideRight
                                                horizontalAlignment: Text.AlignLeft
                                                padding: 6
                                                background: Rectangle {
                                                    radius: Math.min(4, theme.radius)
                                                    color: Qt.alpha(theme.foreground, 0.06)
                                                }
                                            }
                                            Button {
                                                text: qsTr("Run in terminal")
                                                flat: true
                                                focusPolicy: Qt.NoFocus
                                                Material.roundedScale: theme.radius
                                                onClicked: runners.openTerminal(card.modelData.name, checkRow.modelData.fix)
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // Adding or changing a machine.
        Item {
            implicitHeight: editor.implicitHeight
            ScrollView {
                anchors.fill: parent
                contentWidth: availableWidth
                ColumnLayout {
                    id: editor
                    width: parent.width
                    spacing: 10

                    GridLayout {
                        Layout.fillWidth: true
                        // Room for the first row's floating labels.
                        Layout.topMargin: 8
                        columns: 2
                        columnSpacing: 12
                        rowSpacing: 4
                        TextField {
                            id: nameField
                            objectName: "machineName"
                            Layout.fillWidth: true
                            placeholderText: qsTr("Name, e.g. mini-01")
                            Material.roundedScale: theme.radius
                        }
                        TextField {
                            id: hostField
                            objectName: "machineHost"
                            Layout.fillWidth: true
                            placeholderText: qsTr("Address or ssh host")
                            Material.roundedScale: theme.radius
                        }
                        TextField {
                            id: userField
                            Layout.fillWidth: true
                            placeholderText: qsTr("User (optional)")
                            Material.roundedScale: theme.radius
                        }
                        TextField {
                            id: portField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Port (optional)")
                            inputMethodHints: Qt.ImhDigitsOnly
                            validator: IntValidator { bottom: 1; top: 65535 }
                            Material.roundedScale: theme.radius
                        }
                    }

                    Label { text: qsTr("Sign in with"); font.bold: true }
                    RadioButton {
                        id: fileMode
                        text: qsTr("A key file, with its passphrase kept in your keyring")
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 32
                        visible: fileMode.checked
                        spacing: 12
                        ComboBox {
                            id: keyField
                            objectName: "machineKey"
                            Layout.fillWidth: true
                            editable: true
                            Material.roundedScale: theme.radius
                        }
                        TextField {
                            id: passphraseField
                            objectName: "machinePassphrase"
                            Layout.fillWidth: true
                            echoMode: TextInput.Password
                            placeholderText: root.hasPassphrase ? qsTr("Saved. Type to replace it") : qsTr("Passphrase, if the key has one")
                            Material.roundedScale: theme.radius
                        }
                    }
                    RowLayout {
                        Layout.leftMargin: 32
                        visible: fileMode.checked && root.hasPassphrase
                        Label {
                            text: qsTr("The passphrase is in your keyring, not in Hoppr's files.")
                            font.pixelSize: 12
                            color: theme.colors.muted
                        }
                        Button {
                            text: qsTr("Forget it")
                            flat: true
                            Material.roundedScale: theme.radius
                            onClicked: { runners.forgetPassphrase(root.originalName); root.hasPassphrase = false }
                        }
                    }
                    RadioButton {
                        id: agentMode
                        text: qsTr("My ssh agent and ~/.ssh/config")
                    }

                    Label { Layout.topMargin: 6; text: qsTr("On the machine"); font.bold: true }
                    TextField {
                        id: workspaceField
                        objectName: "machineWorkspace"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Workspace folder")
                        font.family: "monospace"
                        Material.roundedScale: theme.radius
                    }
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Hoppr keeps its own clone of each repo here, and one git worktree per ticket on its own branch, so tickets never share a folder and your own checkouts are never touched.")
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignLeft
                        font.pixelSize: 12
                        color: theme.colors.muted
                    }
                    TextField {
                        id: pathField
                        Layout.fillWidth: true
                        placeholderText: qsTr("Extra PATH folders (optional), separated by :")
                        font.family: "monospace"
                        Material.roundedScale: theme.radius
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
    }
}
