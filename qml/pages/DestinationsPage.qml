import QtQuick 2.2
import Sailfish.Silica 1.0
import "../components"

// Home and work address for the car's navigation page ("Zuhause", "Arbeit").
Page {
    id: page
    allowedOrientations: Orientation.All
    property string currentDest: ""
    onStatusChanged: if (status === PageStatus.Activating) currentDest = controller.currentDestination()

    function saveCurrent() {
        if (controller.addCurrentDestinationAsFavorite(destName.text)) {
            destName.text = ""
            destName.focus = false
        } else {
            currentDest = controller.currentDestination() // the route has ended meanwhile
        }
    }

    Component {
        id: renameDialog
        Dialog {
            property int idx: -1
            property alias name: nameField.text
            canAccept: nameField.text.trim().length > 0
            onAccepted: controller.renameFavorite(idx, nameField.text)
            Column {
                width: parent.width
                DialogHeader { acceptText: qsTr("Umbenennen") }
                TextField {
                    id: nameField
                    width: parent.width
                    label: qsTr("Name des Favoriten")
                    focus: true
                    EnterKey.iconSource: "image://theme/icon-m-enter-accept"
                    EnterKey.onClicked: accept()
                }
            }
        }
    }

    SilicaFlickable {
        anchors.fill: parent
        contentHeight: col.height

        Column {
            id: col
            width: parent.width

            IconHeader { title: qsTr("Ziele"); icon: "marker" }

            TextField {
                width: parent.width
                label: qsTr("Zuhause")
                placeholderText: qsTr("Straße Nr, PLZ Ort")
                text: controller.homeAddress
                EnterKey.iconSource: "image://theme/icon-m-enter-next"
                EnterKey.onClicked: work.focus = true
                onActiveFocusChanged: if (!activeFocus) controller.homeAddress = text
            }
            TextField {
                id: work
                width: parent.width
                label: qsTr("Arbeit")
                placeholderText: qsTr("Straße Nr, PLZ Ort")
                text: controller.workAddress
                EnterKey.iconSource: "image://theme/icon-m-enter-close"
                EnterKey.onClicked: focus = false
                onActiveFocusChanged: if (!activeFocus) controller.workAddress = text
            }

            IconSection { text: qsTr("Favoriten"); icon: "star" }
            Repeater {
                id: favs
                model: controller.favorites()
                Connections { target: controller; onDestinationsChanged: favs.model = controller.favorites() }
                delegate: ListItem {
                    id: favItem
                    width: col.width
                    contentHeight: Theme.itemSizeMedium
                    menu: ContextMenu {
                        MenuItem { text: qsTr("Umbenennen"); onClicked: pageStack.push(renameDialog, { idx: index, name: modelData.name }) }
                        MenuItem { text: qsTr("Löschen"); onClicked: favItem.remorseDelete(function() { controller.removeFavorite(index) }) }
                    }
                    Column {
                        x: Theme.horizontalPageMargin
                        width: parent.width - 2 * Theme.horizontalPageMargin
                        anchors.verticalCenter: parent.verticalCenter
                        Label { text: modelData.name; truncationMode: TruncationMode.Fade; width: parent.width }
                        Label {
                            text: modelData.address + (modelData.lat ? " · ✓" : "")
                            font.pixelSize: Theme.fontSizeExtraSmall; color: Theme.secondaryColor
                            truncationMode: TruncationMode.Fade; width: parent.width
                        }
                    }
                }
            }
            TextField {
                id: favName
                width: parent.width
                label: qsTr("Name, z. B. Oma")
                placeholderText: qsTr("Name des Favoriten")
                EnterKey.iconSource: "image://theme/icon-m-enter-next"
                EnterKey.onClicked: favAddr.focus = true
            }
            TextField {
                id: favAddr
                width: parent.width
                label: qsTr("Adresse")
                placeholderText: qsTr("Straße Nr, PLZ Ort")
                EnterKey.enabled: text.length > 3
                EnterKey.iconSource: "image://theme/icon-m-add"
                EnterKey.onClicked: { controller.addFavorite(favName.text, text); favName.text = ""; text = ""; focus = false }
            }
            SectionHeader { text: qsTr("Aktuelles Ziel merken") }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: page.currentDest ? Theme.highlightColor : Theme.secondaryColor
                text: page.currentDest ? page.currentDest : qsTr("Gerade kein Ziel (Route in SailAuto starten)")
            }
            TextField {
                id: destName
                width: parent.width
                visible: page.currentDest !== ""
                label: qsTr("Name, z. B. Oma, Büro Linz")
                placeholderText: qsTr("Name für dieses Ziel")
                EnterKey.iconSource: "image://theme/icon-m-enter-accept"
                EnterKey.onClicked: page.saveCurrent()
            }
            Button {
                id: saveDest
                anchors.horizontalCenter: parent.horizontalCenter
                visible: page.currentDest !== ""
                text: destName.text.trim() ? qsTr("Als „%1“ merken").arg(destName.text.trim()) : qsTr("Aktuelles Ziel merken")
                onClicked: page.saveCurrent()
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                font.pixelSize: Theme.fontSizeExtraSmall
                color: Theme.secondaryHighlightColor
                text: qsTr("Im Auto: Karte → Ziel → ★ oben in der Liste. Beim ersten Mal wird die Adresse gesucht, "
                           + "danach merkt sich SailAuto den Ort (✓) und rechnet sofort die Route. Lange drücken löscht.")
            }
            IconSection { text: qsTr("Navigation"); icon: "navigation" }
            IconSwitch {
                icon: "navigation"
                text: qsTr("SailAuto navigiert selbst")
                description: qsTr("Route offline über OSM Scout Server, sonst online (OpenStreetMap-Routenserver). "
                                  + "Aus: Pure Maps übernimmt (Ziel dort bestätigen).")
                checked: controller.ownNavigation
                onCheckedChanged: controller.ownNavigation = checked
            }

            IconSection { text: qsTr("Karte im Auto"); icon: "map" }
            IconSwitch {
                icon: "map"
                text: qsTr("Live-Karte")
                description: qsTr("Karte auf der Seite Navigation, geneigt, Fahrtrichtung oben. Offline von OSM Scout Server, "
                                  + "sonst online (OpenFreeMap). Position vom GPS des Autos, sonst vom Telefon.")
                checked: controller.mapEnabled
                onCheckedChanged: controller.mapEnabled = checked
            }
            TextField {
                width: parent.width
                visible: controller.mapEnabled
                label: qsTr("Eigene Kartenadresse, z. B. mit Schlüssel ({z} {x} {y})")
                text: controller.mapUrl
                inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoAutoUppercase
                EnterKey.onClicked: focus = false
                onActiveFocusChanged: if (!activeFocus) controller.mapUrl = text
            }
            ComboBox {
                visible: controller.mapEnabled
                label: qsTr("Eigene Position")
                currentIndex: controller.setting("map/marker", 0)
                description: qsTr("Im Auto: das kleine Auto auf der Karte antippen")
                menu: ContextMenu {
                    Repeater {
                        model: 17 // Vehicles::count()
                        MenuItem { text: controller.vehicleName(index) }
                    }
                }
                onCurrentIndexChanged: controller.setSetting("map/marker", currentIndex)
            }
            ComboBox {
                visible: controller.mapEnabled
                label: qsTr("Kartenausschnitt")
                description: qsTr("Weit: mehr Straßen sichtbar, alles kleiner")
                currentIndex: controller.setting("map/range", 0) + 1
                menu: ContextMenu {
                    MenuItem { text: qsTr("Nah") }
                    MenuItem { text: qsTr("Normal") }
                    MenuItem { text: qsTr("Weit") }
                }
                onCurrentIndexChanged: controller.setSetting("map/range", currentIndex - 1)
            }
            ComboBox {
                visible: controller.mapEnabled
                label: qsTr("Kartendetails")
                description: qsTr("Schlicht: nur Straßen, Wasser und Grün, keine Gebäude und Wege")
                currentIndex: controller.setting("map/detail", 0)
                menu: ContextMenu {
                    MenuItem { text: qsTr("Schlicht") }
                    MenuItem { text: qsTr("Ausführlich") }
                }
                onCurrentIndexChanged: controller.setSetting("map/detail", currentIndex)
            }
            IconSwitch {
                icon: "terrain"
                visible: controller.mapEnabled
                text: qsTr("Hangschatten")
                description: qsTr("Berge und Täler leicht schattiert. Die Höhendaten kommen aus dem Internet "
                                  + "(Terrain Tiles bei Amazon) und werden am Telefon gespeichert.")
                checked: controller.setting("map/hillshade", false)
                onCheckedChanged: controller.setSetting("map/hillshade", checked)
            }
            IconSwitch {
                icon: "buildings"
                visible: controller.mapEnabled
                text: qsTr("3D-Gebäude")
                description: qsTr("Gebäude als Blöcke rund ums Auto (bis etwa 350 m), unter 70 km/h. "
                                  + "Kostet etwas Rechenzeit.")
                checked: controller.setting("map/buildings3d", false)
                onCheckedChanged: controller.setSetting("map/buildings3d", checked)
            }
            IconSection { text: qsTr("Tanken"); icon: "fuel" }
            ComboBox {
                label: qsTr("Sprit")
                property var types: ["DIE", "SUP", "GAS"]
                currentIndex: Math.max(0, types.indexOf(controller.setting("fuel/type", "DIE")))
                menu: ContextMenu {
                    MenuItem { text: qsTr("Diesel") }
                    MenuItem { text: qsTr("Super 95") }
                    MenuItem { text: qsTr("Erdgas") }
                }
                onCurrentIndexChanged: controller.setSetting("fuel/type", types[currentIndex])
            }
            ComboBox {
                label: qsTr("Tankwarnung")
                description: qsTr("Meldet das Auto (VW, ExLAP) weniger Reichweite, zeigt SailAuto einmal die günstigsten "
                                  + "Tankstellen in der Nähe (Spritpreise: E-Control, nur Österreich). "
                                  + "Im Auto auch jederzeit: Karte → Ziel → Tanken.")
                property var kms: [0, 50, 80, 120]
                currentIndex: Math.max(0, kms.indexOf(controller.setting("fuel/warnKm", 80)))
                menu: ContextMenu {
                    MenuItem { text: qsTr("Aus") }
                    MenuItem { text: qsTr("unter 50 km") }
                    MenuItem { text: qsTr("unter 80 km") }
                    MenuItem { text: qsTr("unter 120 km") }
                }
                onCurrentIndexChanged: controller.setSetting("fuel/warnKm", kms[currentIndex])
            }
            ComboBox {
                label: qsTr("Tankgröße")
                description: qsTr("Für die Reichweite: der Touran meldet nur Füllstand und Verbrauch, SailAuto rechnet "
                                  + "Füllstand × Tankgröße ÷ Verbrauch.")
                property var sizes: [45, 50, 55, 58, 60, 66, 70]
                currentIndex: Math.max(0, sizes.indexOf(controller.setting("fuel/tankLiters", 58)))
                menu: ContextMenu {
                    Repeater {
                        model: [45, 50, 55, 58, 60, 66, 70]
                        MenuItem { text: modelData + " l" }
                    }
                }
                onCurrentIndexChanged: controller.setSetting("fuel/tankLiters", sizes[currentIndex])
            }
            IconSwitch {
                icon: "download"
                visible: controller.mapEnabled
                text: qsTr("Karte entlang der Route vorladen")
                description: qsTr("Bei Routenstart die Karte für die ganze Strecke laden und am Telefon behalten (für Funklöcher, "
                                  + "ohne OSM Scout Server). Etwa 10–20 MB pro 100 km, höchstens 400 MB.")
                checked: controller.setting("map/prefetch", true)
                onCheckedChanged: controller.setSetting("map/prefetch", checked)
            }
            IconSwitch {
                icon: "eye"
                visible: controller.mapEnabled
                text: qsTr("Ferne Karte scharf (anisotrop 16x)")
                description: qsTr("Nur beim Zeichnen mit der GPU: Mipmaps und anisotrope Filterung, kein Flimmern am Horizont.")
                checked: controller.setting("map/aniso", true)
                onCheckedChanged: controller.setSetting("map/aniso", checked)
            }
            IconSwitch {
                icon: "speed"
                visible: controller.mapEnabled
                text: qsTr("Karte flüssig")
                description: qsTr("So viele Bilder, wie das Auto nimmt (meist 30/s). Aus: etwa 15/s, braucht weniger Strom.")
                checked: controller.setting("map/smooth", true)
                onCheckedChanged: controller.setSetting("map/smooth", checked)
            }

            IconSection { text: qsTr("Stau und Unfälle (TomTom)"); icon: "alert" }
            PasswordField {
                id: trafficKey
                width: parent.width
                label: qsTr("TomTom-Schlüssel (developer.tomtom.com, kostenlos)")
                placeholderText: qsTr("TomTom-Schlüssel")
                text: controller.setting("traffic/key", "")
                EnterKey.iconSource: "image://theme/icon-m-enter-close"
                EnterKey.onClicked: focus = false
                onActiveFocusChanged: if (!activeFocus) controller.setSetting("traffic/key", text.trim())
            }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.secondaryHighlightColor
                font.pixelSize: Theme.fontSizeExtraSmall
                text: qsTr("Nur während der eigenen Navigation, alle 5 min für die nächsten 60 km (~12 Abfragen pro Stunde). "
                           + "Diesen Monat: %1 Abfragen.").arg(controller.trafficRequests())
            }

            IconSection { text: qsTr("Anzeige im Auto"); icon: "night" }
            ComboBox {
                label: qsTr("Aussehen")
                description: [qsTr("Wie das Display des Autos (Lichtsensor, alle 3 s gelesen): dunkel nach 3 s, hell nach 8 s. Ohne Signal vom Auto nach dem Sonnenstand."),
                              qsTr("Immer die helle Anzeige."),
                              qsTr("Immer die dunkle Anzeige."),
                              qsTr("Nur nach dem Sonnenstand am Ort, das Licht-Signal des Autos zählt nicht."),
                              qsTr("Nur nach dem Signal des Autos (Licht, Sensor); kurzes Flackern wird übergangen.")][currentIndex]
                             + qsTr(" Karte und Tasten wechseln gemeinsam, höchstens alle 10 s.")
                currentIndex: controller.setting("ui/theme", 0)
                menu: ContextMenu {
                    MenuItem { text: qsTr("Automatisch") }
                    MenuItem { text: qsTr("Immer hell") }
                    MenuItem { text: qsTr("Immer dunkel") }
                    MenuItem { text: qsTr("Nur Sonnenstand") }
                    MenuItem { text: qsTr("Nur Auto") }
                }
                onCurrentIndexChanged: controller.setSetting("ui/theme", currentIndex)
            }
            ComboBox {
                label: qsTr("Look")
                description: [qsTr("Die bisherigen Farben."),
                              qsTr("Blau wie der Rahmen des MIB2, nachts schwarz mit Eisblau."),
                              qsTr("Hell und dunkel leicht in der Farbe deiner Ambience getönt."),
                              qsTr("Beige mit Orange, nachts braun mit Bernstein.")][currentIndex]
                currentIndex: controller.setting("ui/look", 0)
                menu: ContextMenu {
                    MenuItem { text: qsTr("Standard") }
                    MenuItem { text: qsTr("VW Blau") }
                    MenuItem { text: qsTr("Sailfish") }
                    MenuItem { text: qsTr("Retro") }
                }
                onCurrentIndexChanged: controller.setSetting("ui/look", currentIndex)
            }
            IconSwitch {
                icon: "eye"
                text: qsTr("Farbe der Ambience")
                description: qsTr("Die Akzentfarbe im Auto folgt der Ambience des Telefons (nur Look Standard und Sailfish). "
                                  + "Aus: feste Farbe des Looks. Beim Autoradio färbt das Senderlogo den Akzent.")
                checked: controller.setting("ui/ambience", true)
                onCheckedChanged: controller.setSetting("ui/ambience", checked)
            }
            IconSwitch {
                icon: "eye"
                text: qsTr("Tasten bei Annäherung")
                description: qsTr("VW: Beim Fahren blendet die Karte „Ziel“ aus und zeigt es, sobald eine Hand zum Display kommt "
                                  + "(Näherungssensor des Autos). Antippen geht immer.")
                checked: controller.setting("ui/handControls", true)
                onCheckedChanged: controller.setSetting("ui/handControls", checked)
            }
            ComboBox {
                label: qsTr("Leiste im Auto")
                description: qsTr("Links: Uhr und Seiten am Fahrerrand. Unten / Oben: Uhr, Seiten und nächste Abbiegung bzw. "
                                  + "Musik in einer Zeile, die Karte wird breiter.")
                currentIndex: controller.setting("ui/barPos", controller.setting("ui/barBottom", false) ? 1 : 0)
                menu: ContextMenu {
                    MenuItem { text: qsTr("Links") }
                    MenuItem { text: qsTr("Unten") }
                    MenuItem { text: qsTr("Oben") }
                }
                onCurrentIndexChanged: controller.setSetting("ui/barPos", currentIndex)
            }
            IconSwitch {
                icon: "apps"
                text: qsTr("Leiste bei Annäherung")
                description: qsTr("VW: Die Leiste (Uhr, Start, Karte, Musik …) verschwindet, Karte und Seiten werden größer. "
                                  + "Sie gleitet herein, sobald eine Hand zum Display kommt; Tippen an ihren Rand holt sie auch.")
                checked: controller.setting("ui/handRail", true)
                onCheckedChanged: controller.setSetting("ui/handRail", checked)
            }
            IconSwitch {
                icon: "battery"
                text: qsTr("Stromsparen")
                description: qsTr("Ruhige Seiten nur 1 Bild/s statt 30, volle Rate sobald sich etwas bewegt oder du tippst.")
                checked: controller.setting("power/save", true)
                onCheckedChanged: controller.setSetting("power/save", checked)
            }
            IconSwitch {
                icon: "chip"
                text: qsTr("Hardware-Videokodierer")
                description: qsTr("Bild fürs Auto mit dem Video-Chip des Telefons kodieren (droidmedia): spart viel Akku. "
                                  + "Klappt es nicht, nimmt SailAuto Software und versucht es nicht noch einmal (Protokoll).")
                checked: controller.setting("video/hw", true)
                onCheckedChanged: controller.setSetting("video/hw", checked)
            }
            IconSwitch {
                icon: "monitor"
                text: qsTr("Mit der GPU zeichnen")
                description: qsTr("Bildschirm und Karte über OpenGL: weniger Last für den Prozessor. Geht es nicht, "
                                  + "nimmt SailAuto von selbst die CPU (steht im Protokoll).")
                checked: controller.setting("ui/gpu", true)
                onCheckedChanged: controller.setSetting("ui/gpu", checked)
            }
            IconSection { text: qsTr("Hinweis"); icon: "info" }
            Label {
                x: Theme.horizontalPageMargin
                width: parent.width - 2 * Theme.horizontalPageMargin
                wrapMode: Text.Wrap
                color: Theme.secondaryHighlightColor
                font.pixelSize: Theme.fontSizeSmall
                text: qsTr("Im Auto unter Navigation: Zuhause/Arbeit antippen schickt die Adresse an Pure Maps. "
                           + "Am Telefon das Ergebnis antippen und „Route“, dann im Auto „Navigation starten“.")
            }
        }
    }
}
