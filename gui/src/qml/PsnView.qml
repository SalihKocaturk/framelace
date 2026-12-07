import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

import org.streetpea.chiaking

Rectangle {
    id: view
    property bool allowClose: false
    property bool cancelling: false
    property bool textVisible: true
    property bool registOnly: false
    property list<Item> restoreFocusItems
    color: "#07080d"

    StackView.onActivated: infoLabel.visible = false

    function stop() {
        if (!allowClose)
            return;
        allowClose = false;
        cancelling = true;
        infoLabel.text = qsTr("Cancelling");
        Chiaki.psnCancel(false);
    }

    function grabInput(item) {
        Chiaki.window.grabInput();
        restoreFocusItems.push(Window.window.activeFocusItem);
        if (item)
            item.forceActiveFocus(Qt.TabFocusReason);
    }

    function releaseInput() {
        Chiaki.window.releaseInput();
        let item = restoreFocusItems.pop();
        if (item && item.visible)
            item.forceActiveFocus(Qt.TabFocusReason);
    }

    Keys.onEscapePressed: view.stop()

    Shortcut {
        sequence: "Ctrl+Q"
        onActivated: view.stop()
    }

    MouseArea {
        anchors.fill: parent
        enabled: view.allowClose
        acceptedButtons: Qt.RightButton
        onClicked: view.stop()
    }

    // Same look as the stream's connecting screen: the lace strip, a title, a muted hint
    Item {
        id: spinner
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -48
        width: laceRow.implicitWidth
        height: 28
        visible: !errorTitleLabel.visible
        property real phase: 0
        NumberAnimation on phase {
            running: spinner.visible
            from: 0; to: 10
            duration: 1400
            loops: Animation.Infinite
        }
        Row {
            id: laceRow
            anchors.centerIn: parent
            spacing: 4
            Repeater {
                model: 10
                Rectangle {
                    required property int index
                    width: 6
                    height: 28
                    radius: 2
                    color: index % 2 === 0 ? "#eef0f5" : "transparent"
                    border.width: index % 2 === 0 ? 0 : 1.5
                    border.color: "#6ea8ff"
                    opacity: Math.floor(spinner.phase) === index ? 1.0 : 0.22
                    Behavior on opacity { NumberAnimation { duration: 280; easing.type: Easing.OutCubic } }
                }
            }
        }
    }

    Text {
        id: infoLabel
        anchors {
            top: spinner.bottom
            horizontalCenter: parent.horizontalCenter
            topMargin: 28
        }
        width: Math.min(parent.width - 64, 560)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        opacity: textVisible ? 1.0: 0.0
        visible: opacity
        text: qsTr("Connecting over the internet")
        font.family: "Geist"
        font.pixelSize: 20
        font.weight: Font.Medium
        color: "#eef0f5"
        Behavior on opacity { NumberAnimation { duration: 250 } }
    }

    Text {
        id: closeMessageLabel
        anchors {
            top: infoLabel.bottom
            horizontalCenter: parent.horizontalCenter
            topMargin: 10
        }
        horizontalAlignment: Text.AlignHCenter
        lineHeight: 1.4
        font.family: "Geist"
        font.pixelSize: 14
        color: "#7a8296"
        opacity: (textVisible && !cancelling) ? 1.0: 0.0
        visible: opacity
        text: {
            var typeString = registOnly ? qsTr("Registering through PSN") : qsTr("Through PSN")
            var key = Chiaki.controllers.length ? (root.controllerButton("circle").includes("deck") ? "B" : "Circle") : qsTr("Esc or right-click")
            return typeString + "\n" + qsTr("Press %1 to cancel").arg(key)
        }
    }

    Text {
        id: errorTitleLabel
        anchors {
            bottom: parent.verticalCenter
            horizontalCenter: parent.horizontalCenter
        }
        font.family: "Geist"
        font.pixelSize: 20
        font.weight: Font.Medium
        color: "#eef0f5"
        visible: text
        onVisibleChanged: {
            if (visible) {
                textVisible = false
                view.allowClose = false
                view.grabInput(errorTitleLabel)
            }
        }
        Keys.onReturnPressed: root.showMainView()
        Keys.onEscapePressed: root.showMainView()
    }

    Text {
        id: errorTextLabel
        anchors {
            top: errorTitleLabel.bottom
            horizontalCenter: parent.horizontalCenter
            topMargin: 10
        }
        width: Math.min(parent.width - 64, 560)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        font.family: "Geist"
        font.pixelSize: 14
        color: "#a3a9b8"
    }

    Timer {
        id: closeTimer
        interval: 1500
        running: true
        onTriggered: {
            view.allowClose = true
            infoLabel.visible = infoLabel.opacity
        }
    }

    Timer {
        id: failTimer
        interval: 2000
        running: false
        onTriggered: root.showMainView()
    }

    Dialog {
        id: sessionPinDialog
        parent: Overlay.overlay
        x: Math.round((root.width - width) / 2)
        y: Math.round((root.height - height) / 2)
        title: qsTr("Console Login PIN")
        modal: true
        closePolicy: Popup.NoAutoClose
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAboutToShow: {
            standardButton(Dialog.Ok).enabled = Qt.binding(function() {
                return pinField.acceptableInput;
            });
            textVisible = false
            view.grabInput(pinField);
        }
        onClosed: {
            textVisible = true
            view.releaseInput()
        }
        onAccepted: Chiaki.enterPin(pinField.text)
        onRejected: Chiaki.stopSession(false)
        Material.roundedScale: Material.MediumScale

        TextField {
            id: pinField
            echoMode: Chiaki.settings.streamerMode ? TextInput.Password : TextInput.Normal
            implicitWidth: 200
            validator: RegularExpressionValidator { regularExpression: /[0-9]{4}/ }
            Keys.onReturnPressed: {
                if(sessionPinDialog.standardButton(Dialog.Ok).enabled)
                    sessionPinDialog.standardButton(Dialog.Ok).clicked()
            }
        }
    }

    Connections {
        target: Chiaki

        function onConnectStateChanged() 
        {
            switch(Chiaki.connectState)
            {
                case Chiaki.PsnConnectState.LinkingConsole:
                    infoLabel.text = registOnly ? qsTr("Registering your console") : qsTr("Linking with your console")
                    view.allowClose = false
                    break
                case Chiaki.PsnConnectState.RegisteringConsole:
                    view.registOnly = true;
                    break
                case Chiaki.PsnConnectState.RegistrationFinished:
                    infoLabel.text = qsTr("Console registered")
                    failTimer.restart()
                    break
                case Chiaki.PsnConnectState.DataConnectionStart:
                    infoLabel.text = qsTr("Console linked, opening the connection")
                    view.allowClose = true
                    break
                case Chiaki.PsnConnectState.DataConnectionFinished:
                    view.allowClose = false
                    break
                case Chiaki.PsnConnectState.ConnectFailed:
                    if(!cancelling)
                        infoLabel.text = qsTr("Connection over PSN failed")
                    failTimer.running = true
                    break
                case Chiaki.PsnConnectState.ConnectFailedStart:
                    if(!cancelling)
                        infoLabel.text = qsTr("PSN couldn't reach your console. Try again.")
                    failTimer.running = true
                    break
                case Chiaki.PsnConnectState.ConnectFailedConsoleUnreachable:
                    if(!cancelling)
                        infoLabel.text = qsTr("Couldn't reach your console over this connection. This network type may not be supported.")
                    failTimer.running = true
                    break
                case Chiaki.PsnConnectState.WaitingForInternet:
                    infoLabel.text = qsTr("Waiting for an internet connection")
                    break
            }
        }

        function onSessionChanged() 
        {
            if (!Chiaki.session) {
                if (errorTitleLabel.text)
                    failTimer.start();
                else if(!failTimer.running)
                    root.showMainView();
            }
        }

        function onSessionError(title, text)
        {
            errorTitleLabel.text = title;
            errorTextLabel.text = text;
            closeTimer.start();
        }

        function onSessionPinDialogRequested() 
        {
            if (sessionPinDialog.opened)
                return;
            sessionPinDialog.open();
        }
    }
}
