import QtQuick 2.2
import Sailfish.Silica 1.0
import "../js/Google.js" as Google
import "../js/Store.js" as Store

Page {
    id: page
    allowedOrientations: Orientation.All

    property string mode: Google.signedIn() ? "in" : "idle"   // idle | waiting | in
    property string userCode: ""
    property string verifyUrl: ""
    property string deviceCode: ""
    property string message: ""
    property int pollMs: 5000
    property double expiresAt: 0

    function begin() {
        Store.set("client_id", idField.text.trim())
        Store.set("client_secret", secretField.text.trim())
        message = ""
        Google.startDeviceFlow(function (err, j) {
            if (err) { message = err; return }
            userCode = j.user_code
            verifyUrl = j.verification_url
            deviceCode = j.device_code
            pollMs = Math.max(j.interval || 5, 5) * 1000
            expiresAt = Date.now() + j.expires_in * 1000
            mode = "waiting"
            timer.interval = pollMs
            timer.restart()
        })
    }

    Timer {
        id: timer
        repeat: true
        onTriggered: {
            if (Date.now() > page.expiresAt) {
                stop(); page.mode = "idle"; page.message = qsTr("Code expired, try again"); return
            }
            Google.pollDeviceFlow(page.deviceCode, function (st, info) {
                if (st === "ok") {
                    timer.stop(); page.mode = "in"; app.reload()
                } else if (st === "slow") {
                    timer.interval += 5000
                } else if (st === "error") {
                    timer.stop(); page.mode = "idle"; page.message = info
                }
            })
        }
    }
    onStatusChanged: if (status === PageStatus.Deactivating) timer.stop()

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: col.height + Theme.paddingLarge

        Column {
            id: col
            width: parent.width
            PageHeader { title: qsTr("Google account") }

            // --- signed in ---
            Label {
                visible: page.mode === "in"
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.highlightColor
                text: qsTr("Signed in. Read-only access to your calendars.")
            }
            Button {
                visible: page.mode === "in"
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Sign out")
                onClicked: { Google.signOut(); app.events = []; page.mode = "idle" }
            }

            // --- setup ---
            Label {
                visible: page.mode === "idle"
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.secondaryHighlightColor
                text: qsTr("Google requires your own OAuth client. In Google Cloud Console: " +
                           "enable the Google Calendar API, create an OAuth client of type " +
                           "\"TVs and Limited Input devices\", and paste its ID and secret here.")
            }
            TextField {
                id: idField
                visible: page.mode === "idle"
                width: parent.width
                label: qsTr("Client ID")
                placeholderText: label
                text: Google.clientId()
                inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                EnterKey.iconSource: "image://theme/icon-m-enter-next"
                EnterKey.onClicked: secretField.focus = true
            }
            TextField {
                id: secretField
                visible: page.mode === "idle"
                width: parent.width
                label: qsTr("Client secret")
                placeholderText: label
                text: Google.clientSecret()
                echoMode: TextInput.PasswordEchoOnEdit
                inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
                EnterKey.iconSource: "image://theme/icon-m-enter-close"
                EnterKey.onClicked: focus = false
            }
            Button {
                visible: page.mode === "idle"
                anchors.horizontalCenter: parent.horizontalCenter
                enabled: idField.text.trim() !== "" && secretField.text.trim() !== ""
                text: qsTr("Sign in")
                onClicked: page.begin()
            }

            // --- waiting for the user ---
            Label {
                visible: page.mode === "waiting"
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                text: qsTr("Open this address in any browser and enter the code:")
            }
            Label {
                visible: page.mode === "waiting"
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                color: Theme.highlightColor
                text: page.verifyUrl
            }
            Label {
                visible: page.mode === "waiting"
                anchors.horizontalCenter: parent.horizontalCenter
                font.pixelSize: Theme.fontSizeHuge
                font.bold: true
                color: Theme.highlightColor
                text: page.userCode
            }
            Button {
                visible: page.mode === "waiting"
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Open in browser")
                onClicked: Qt.openUrlExternally(page.verifyUrl)
            }
            BusyIndicator {
                visible: page.mode === "waiting"
                anchors.horizontalCenter: parent.horizontalCenter
                running: visible
                size: BusyIndicatorSize.Medium
            }
            Button {
                visible: page.mode === "waiting"
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Cancel")
                onClicked: { timer.stop(); page.mode = "idle" }
            }

            Label {
                visible: page.message !== ""
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.errorColor
                text: page.message
            }
        }
        VerticalScrollDecorator {}
    }
}
