import QtQuick 2.2
import Sailfish.Silica 1.0
import "../components"

// Outside servers and links to other apps: what SailAuto may use
Page {
    id: page
    allowedOrientations: Orientation.All

    property var services: controller.services()
    property var deps: controller.dependencies()
    property var results: ({})

    property string summary: ""

    property int ytAsked: 0

    function reload() { services = controller.services() }
    function testAll() {
        var r = page.results
        for (var i = 0; i < page.services.length; ++i) r[page.services[i].key] = qsTr("prüfe …")
        page.results = r
        page.resultsChanged()
        page.summary = qsTr("Selbsttest läuft …")
        controller.testAllServices()
    }

    Connections {
        target: controller
        onSelfTestDone: page.summary = summary
        onYtDlpInfoChanged: page.ytAsked++ // the version came later
        onServiceTested: {
            var r = page.results
            r[key] = (ok ? "✓ " : "✗ ") + text
            page.results = r
            page.resultsChanged()
        }
    }

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: column.height + Theme.paddingLarge

        PullDownMenu {
            MenuItem {
                text: qsTr("Selbsttest")
                onClicked: page.testAll()
            }
        }

        Column {
            id: column
            width: parent.width
            spacing: Theme.paddingSmall

            IconHeader { title: qsTr("Dienste"); icon: "link" }

            IconSwitch {
                icon: "wifi"
                text: qsTr("Nur offline")
                description: qsTr("Nichts geht ins Internet. Karte, Route und Suche kommen dann nur vom OSM Scout Server "
                                  + "auf dem Telefon; Wetter, Ortsschilder, Radiosuche und Verkehr sind aus. "
                                  + "Eigene Adressen unten bleiben erlaubt.")
                checked: controller.setting("svc/offlineOnly", false)
                onCheckedChanged: { controller.setSetting("svc/offlineOnly", checked); page.reload() }
            }

            Button {
                anchors.horizontalCenter: parent.horizontalCenter
                text: qsTr("Selbsttest aller Dienste")
                onClicked: page.testAll()
            }
            Label {
                visible: page.summary !== ""
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeSmall
                color: Theme.highlightColor
                text: page.summary
            }

            IconSection { text: qsTr("Server"); icon: "link" }

            Repeater {
                model: page.services
                delegate: Column {
                    width: column.width
                    property var svc: modelData
                    ComboBox {
                        id: combo
                        label: svc.title
                        // menu entries -> stored mode (0 auto, 1 phone, 2 online, 3 own address, 4 off)
                        property var modes: {
                            var m = [0]
                            if (svc.hasOffline) m.push(1)
                            m.push(2)
                            if (svc.customAllowed) m.push(3)
                            if (svc.key !== "map") m.push(4)
                            return m
                        }
                        currentIndex: Math.max(0, modes.indexOf(svc.mode))
                        description: {
                            var t = ""
                            if (svc.effective !== svc.mode)
                                t = svc.effective === 4 ? qsTr("Jetzt aus (Nur offline). ")
                                                        : qsTr("Jetzt nur Telefon (Nur offline). ")
                            if (svc.key === "map") t += qsTr("Eigene Kartenadresse und Karte aus: Seite Ziele. ")
                            t += qsTr("Standard: ") + svc.defaultOnline
                            if (svc.fallback) t += qsTr(" · Ersatz: ") + svc.fallback
                            return t
                        }
                        menu: ContextMenu {
                            Repeater {
                                model: combo.modes
                                MenuItem {
                                    text: [svc.hasOffline ? qsTr("Automatisch (Telefon, sonst online)") : qsTr("An"),
                                           qsTr("Nur Telefon (OSM Scout Server)"), qsTr("Nur online"),
                                           qsTr("Eigene Adresse"), qsTr("Aus")][modelData]
                                }
                            }
                        }
                        onCurrentIndexChanged: {
                            var m = modes[currentIndex]
                            if (m === undefined || m === svc.mode) return
                            controller.setSetting("svc/" + svc.key + "/mode", m)
                            page.reload()
                        }
                    }
                    ComboBox {
                        visible: svc.key === "video"
                        width: parent.width
                        label: qsTr("Weg zu YouTube")
                        currentIndex: Number(controller.setting("video/source", 0))
                        description: (currentIndex === 1 ? qsTr("Nur Piped.")
                                      : currentIndex === 2 ? qsTr("Nur yt-dlp auf dem Telefon: Suche, Playlists, Abspielen. Keine Trends.")
                                      : qsTr("Wie FinTube: yt-dlp auf dem Telefon für Suche und Abspielen (Bild und Ton getrennt, bis 480p), Piped nur als Ersatz und für Trends."))
                                     + " " + (visible && page.ytAsked >= 0 ? controller.ytDlpInfo() : "")
                        menu: ContextMenu {
                            MenuItem { text: qsTr("Automatisch (yt-dlp, sonst Piped)") }
                            MenuItem { text: qsTr("Nur Piped") }
                            MenuItem { text: qsTr("Nur yt-dlp") }
                        }
                        onCurrentIndexChanged: controller.setSetting("video/source", currentIndex)
                    }
                    TextField {
                        visible: svc.mode === 3
                        width: parent.width
                        label: qsTr("Adresse für %1").arg(svc.title)
                        placeholderText: svc.defaultOnline
                        text: svc.url
                        inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoPredictiveText
                        EnterKey.iconSource: "image://theme/icon-m-enter-accept"
                        EnterKey.onClicked: { focus = false }
                        onActiveFocusChanged: if (!activeFocus && text !== svc.url) {
                            controller.setSetting("svc/" + svc.key + "/url", text.trim())
                            page.reload()
                        }
                    }
                    BackgroundItem {
                        width: parent.width
                        height: Theme.itemSizeExtraSmall
                        onClicked: {
                            var r = page.results
                            r[svc.key] = qsTr("prüfe …")
                            page.results = r
                            page.resultsChanged()
                            controller.testService(svc.key)
                        }
                        Label {
                            x: Theme.horizontalPageMargin
                            width: parent.width - 2 * Theme.horizontalPageMargin
                            anchors.verticalCenter: parent.verticalCenter
                            truncationMode: TruncationMode.Fade
                            font.pixelSize: Theme.fontSizeExtraSmall
                            color: parent.highlighted ? Theme.highlightColor : Theme.secondaryHighlightColor
                            text: page.results[svc.key] ? page.results[svc.key] : qsTr("Testen")
                        }
                    }
                }
            }

            IconSection { text: qsTr("Andere Apps"); icon: "apps" }

            IconSwitch {
                icon: "music"
                text: qsTr("TuneBridge")
                description: qsTr("Listen und Suche von TuneBridge in der Musikliste im Auto")
                checked: controller.setting("link/tunebridge", true)
                onCheckedChanged: controller.setSetting("link/tunebridge", checked)
            }
            IconSwitch {
                icon: "podcast"
                text: qsTr("Sailcast")
                description: qsTr("Podcast-Abos und Folgenlänge aus Sailcast")
                checked: controller.setting("link/sailcast", true)
                onCheckedChanged: controller.setSetting("link/sailcast", checked)
            }
            IconSwitch {
                icon: "radio"
                text: qsTr("SailWave")
                description: qsTr("Deine Radiosender aus SailWave")
                checked: controller.setting("link/sailwave", true)
                onCheckedChanged: controller.setSetting("link/sailwave", checked)
            }
            IconSwitch {
                icon: "car"
                text: qsTr("Fahrzeugdaten (VW, ExLAP)")
                description: qsTr("Bei VW, Audi, Skoda, Seat: Tank, Reichweite, Temperaturen über den Datenkanal des Autos. "
                                  + "Alles wird für die Auswertung in Dokumente/SailAuto/Fahrzeugdaten gespeichert (bleibt am Telefon). "
                                  + "Wirkt ab der nächsten Verbindung.")
                checked: controller.setting("link/exlap", true)
                onCheckedChanged: controller.setSetting("link/exlap", checked)
            }
            ComboBox {
                id: obdMode
                width: parent.width
                label: qsTr("OBD2-Adapter (ELM327)")
                currentIndex: Number(controller.setting("obd/mode", 0))
                description: currentIndex === 1 ? qsTr("Telefon mit dem WLAN des Adapters verbinden (meist „OBDII“ / „WiFi_OBDII“). Achtung: dann kein mobiles Internet über WLAN.")
                           : currentIndex === 2 ? qsTr("Adapter zuerst in den Bluetooth-Einstellungen koppeln (PIN meist 1234 oder 0000).")
                           : currentIndex === 3 ? qsTr("Für Adapter, die auch mit dem iPhone gehen (z. B. XTOOL AD20, vLinker BLE). Nicht koppeln: SailAuto sucht ihn selbst. Testmodus: alle Kanäle des Adapters und seine ersten Antworten stehen im Protokoll.")
                           : qsTr("Stecker in der OBD-Buchse (Fahrerfußraum): Drehzahl, Kühlmittel- und Öltemperatur, Bordspannung, Fehlercodes. Nur lesen, nichts wird gelöscht. Wirkt ab der nächsten Verbindung.")
                menu: ContextMenu {
                    MenuItem { text: qsTr("Aus") }
                    MenuItem { text: qsTr("WLAN") }
                    MenuItem { text: qsTr("Bluetooth") }
                    MenuItem { text: qsTr("Bluetooth LE (Test)") }
                }
                onCurrentIndexChanged: controller.setSetting("obd/mode", currentIndex)
            }
            TextField {
                visible: obdMode.currentIndex > 0
                width: parent.width
                property string key: obdMode.currentIndex === 3 ? "obd/ble" : obdMode.currentIndex === 2 ? "obd/bt" : "obd/host"
                label: obdMode.currentIndex === 3 ? qsTr("Bluetooth-Adresse (leer = nach Namen suchen)")
                     : obdMode.currentIndex === 2 ? qsTr("Bluetooth-Adresse des Adapters") : qsTr("Adresse des Adapters")
                placeholderText: obdMode.currentIndex >= 2 ? "AA:BB:CC:DD:EE:FF" : "192.168.0.10:35000"
                text: controller.setting(key, obdMode.currentIndex >= 2 ? "" : "192.168.0.10:35000")
                inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoPredictiveText
                EnterKey.iconSource: "image://theme/icon-m-enter-accept"
                EnterKey.onClicked: { focus = false }
                onActiveFocusChanged: if (!activeFocus) controller.setSetting(key, text.trim())
            }
            IconSwitch {
                icon: "account"
                text: qsTr("Kontakte und Anrufliste")
                description: qsTr("Telefonseite im Auto mit deinen Kontakten (wirkt ab der nächsten Verbindung)")
                checked: controller.setting("link/contacts", true)
                onCheckedChanged: controller.setSetting("link/contacts", checked)
            }
            IconSwitch {
                icon: "bell"
                text: qsTr("Benachrichtigungen")
                description: qsTr("Nachrichten anderer Apps als Hinweis im Auto")
                checked: controller.notifyToCar
                onCheckedChanged: controller.notifyToCar = checked
            }
            IconSwitch {
                icon: "volume"
                text: qsTr("Nachrichten vorlesen (Speech Note)")
                description: qsTr("Sprachtaste am Lenkrad oder 🔔 im Auto: neue Nachrichten werden vorgelesen, Musik pausiert solange. "
                                  + "Braucht die App Speech Note mit einer deutschen Stimme. Antippen eines Hinweises liest ihn vor.")
                checked: controller.setting("notify/read", true)
                onCheckedChanged: controller.setSetting("notify/read", checked)
            }
            IconSwitch {
                icon: "volume"
                text: qsTr("Sprachtaste liest vor")
                description: qsTr("Aus: die Sprachtaste bleibt frei.")
                checked: controller.setting("notify/readKey", true)
                onCheckedChanged: controller.setSetting("notify/readKey", checked)
            }
            TextArea {
                width: parent.width
                label: qsTr("Schnellantworten für SMS, eine pro Zeile (max. 6)")
                placeholderText: qsTr("Bin am Fahren, melde mich später.\nOk, passt.\nRufe gleich zurück.")
                text: controller.setting("notify/replies", "")
                onTextChanged: controller.setSetting("notify/replies", text)
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * x
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryColor
                text: qsTr("Im Auto: App „Nachrichten“ zeigt die Benachrichtigungen dieser Fahrt (nur im Speicher, nicht gespeichert). "
                           + "SMS von einer Nummer oder einem Kontakt: „Antworten“ mit einem Tipp, „Anrufen“. "
                           + "Mit laufender Route steht „Ankunft ca. …“ zuerst.")
            }

            IconSection { text: qsTr("Auf dem Telefon gefunden"); icon: "info" }

            Repeater {
                model: page.deps
                delegate: DetailItem {
                    label: modelData.name
                    value: (modelData.found ? qsTr("ja") : qsTr("nein")) + " · " + modelData.note
                }
            }
        }
        VerticalScrollDecorator {}
    }
}
