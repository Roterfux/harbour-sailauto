# Bestell-App für tasty.at – Entwurf

Stand: 23.12.2026. Status: wartet auf Freigabe. Eigenständige App, kein Teil von SailAuto;
das Dokument liegt nur hier, bis es das eigene Repository gibt.

## Worum es geht

Eine Sailfish-OS-App, mit der man beim Tasty Restaurant Gleisdorf (tasty.at) echt bestellen
kann. Angenommener Grund (nicht bestätigt): Es gibt dafür keine Sailfish-App.

**Ziele**
- Speisekarte schnell und nativ durchsehen, auch bei schlechtem Netz.
- Mit einem Tipp vom Gericht zur Bestellung im Shop.
- Lieblingsgerichte wiederfinden.

**Nicht enthalten:** eigener Warenkorb, eigene Kasse, Bestellstatus, Kundenkonto,
Tischreservierung, Benachrichtigungen, andere Restaurants, Gerichtebilder.

**Darf nicht passieren**
- Die App schickt selbst eine Bestellung ab oder drückt im Shop Knöpfe.
- Die App wirkt wie die offizielle App des Restaurants.
- Veraltete Preise sehen aus wie aktuelle.

## Geprüfte Fakten

| Fakt | Quelle / Prüfung |
|---|---|
| Restaurantdaten: Öffnungszeiten, Liefergebiete, Zahlungsarten | `https://tasty.at/restaurants.json` |
| Speisekarte: 31 Kategorien, 182 Artikel (219 Einträge, manche in mehreren Kategorien), ca. 250 KB | `https://tasty.at/menu.json?property=635cfd2119d8ceffaa50773a` |
| Es gibt noch keine Schnittstelle zum Bestellen; Gäste sollen auf die Shop-Seite | `https://tasty.at/llms.txt` |
| `/api/`, `/cart`, `/user`, `/orders` sind für automatische Zugriffe gesperrt | `https://tasty.at/robots.txt` |
| `https://tasty.at/article/<Artikel>/<Restaurant>` öffnet ein Gericht direkt, mit „Hinzufügen“ | in Chromium geladen, nichts hinzugefügt |
| Ist noch keine Bestellart gewählt, setzt der Shop dabei Abholung; eine schon gewählte Lieferung bleibt über weitere Gericht-Links erhalten | in Chromium geprüft, mit vorab gesetzter Bestellart |
| Abholung ist meist 20 % billiger (Cola 2,80 statt 3,50 €); die Artikelseite im Shop zeigt den vollen Preis, laut Karte wird der Rabatt „automatisch abgezogen“ | Daten und Artikelseite; Abzug im Warenkorb in Schritt 0 prüfen |
| Drei Einträge kosten 0 €: zwei „3 Pizzen“-Pakete (Preis steckt in den Pflichtoptionen) und der Hinweis „ABHOLAKTION“ | `menu.json` |
| Keine der 2655 Auswahlen in den Optionen nennt Allergene | `menu.json` |
| `https://www.tasty.at` hat kein passendes Zertifikat | immer ohne „www“ verwenden |
| Liefergebiete haben Radius, aber keinen Mittelpunkt | die App kann nicht sagen, welches Gebiet für eine Adresse gilt |
| `vegan`, `vegetarian`, `glutenFree` sind bei keinem Artikel gesetzt; 166 von 219 Einträgen nennen Allergene | keine Diätfilter; fehlende Angabe heißt „keine Angabe“, nicht „frei von“ |

### Größtes Risiko: Browser-Engine

Zwischen 79 und 99 % der Shop-CSS-Dateien stehen in `@layer`. Das kann Gecko erst ab
Version 97; `Object.hasOwn` im Skript braucht 92. Sailfish OS 5.0 kam mit ESR 91, der Quellcode
steht inzwischen auf ESR 115.39. Welche Sailfish-Version ESR 115 ausliefert, ist nicht geklärt.
Mit ESR 91 ist der Shop voraussichtlich unbenutzbar.

## Wege

- **A – Karte nativ, Kasse im Shop (gewählt).** Nutzt nur veröffentlichte Daten und Links.
  Nachteil: Extras, Warenkorb und Bezahlung sind Webseite.
- **B – alles nativ.** Schöner, braucht aber Zusage und Zugang vom Betreiber (Shopsystem
  DigiServe). Kann später auf A aufsetzen.
- **C – nur Website-Hülle.** Kaum Mehrwert gegenüber dem Browser.

## So sieht es aus

```
 Speisekarte            Kategorie / Suche       Gericht
 ┌──────────────────┐   ┌──────────────────┐   ┌──────────────────┐
 │ Geöffnet bis 22  │   │ Margherita     ☆ │   │ Margherita     ★ │
 │ [Suche________]  │   │   Abholung  €    │   │ Beschreibung     │
 │ ★ Favoriten      │ → │   Lieferung €    │ → │ Preise           │
 │ Vorspeisen    10 │   │ Tonno          ☆ │   │ Allergene A, G   │
 │ Suppen         7 │   │   …              │   │ Extras (Ansicht) │
 │ …                │   └──────────────────┘   │ [ Im Shop öffnen]│
 └──────────────────┘                          └──────────────────┘
```

- **Speisekarte:** Öffnungsstatus, Suche, Favoriten, Kategorien in Reihenfolge des Shops.
  Menü: Aktualisieren, Warenkorb im Shop, Restaurant-Info, Allergenfilter, Über.
- **Suche** über Name und Beschreibung, ohne Groß-/Kleinschreibung. Jeder Artikel nur einmal.
- **Allergenfilter:** blendet Gerichte aus, die ein gewähltes Allergen nennen. Gerichte ohne Angabe
  bleiben sichtbar mit „keine Allergenangabe“, Gerichte mit Optionen ohne Angabe mit „Auswahl ohne
  Allergenangabe“. Beide stehen bei aktivem Filter in einem eigenen Abschnitt „Unklar“ am Ende. Dazu immer: „Angaben ohne Gewähr, im Restaurant nachfragen.“
- **Gericht:** Preise für Abholung und Lieferung; gibt es nur einen, steht nur dieser da.
  Bei rabattierter Abholung steht der reguläre Preis klein daneben. Pakete mit 0 € zeigen „ab“ plus
  die günstigste erlaubte Pflichtauswahl; der Eintrag „ABHOLAKTION“ erscheint als Hinweis, nicht als Gericht.
  Extras mit Aufpreis und erlaubter Anzahl nur zum Lesen, gewählt wird im Shop.
- **Shop-Seite:** WebView in der App. Der Warenkorb bleibt erhalten, wenn man zur Karte
  zurückgeht und das nächste Gericht öffnet. „Warenkorb im Shop“ öffnet `https://tasty.at/cart`.
  Beim ersten Öffnen nach jedem App-Start kommt zuerst die Shop-Karte
  (`/menu/<Restaurant>`), wo der Shop selbst nach Abholung oder Lieferung fragt; danach führt
  „Weiter zum Gericht“ zum gewählten Gericht. Ab dann öffnen Gerichte direkt.
- **Restaurant-Info:** Adresse, Telefon (öffnet die Telefon-App), Öffnungszeiten, Liefergebiete mit
  Mindestbestellwert und Gebühr, Zahlungsarten. Welches Gebiet gilt, prüft der Shop.
- **Cover:** App-Name und Öffnungsstatus.
- **Über:** „Inoffizielle App, nicht vom Restaurant.“

## Regeln

- **Zwischenspeicher:** letzte Karte lokal. Beim Start sofort anzeigen und neu laden, wenn sie älter
  als 1 Stunde ist; sonst nur auf Wunsch. Kein Laden im Hintergrund.
- **Ohne Netz:** gespeicherte Karte mit „Stand: Datum, Uhrzeit“. Ohne gespeicherte Karte eine
  Fehlermeldung mit „Erneut versuchen“.
- **Kaputte oder geänderte Daten** ersetzen nie die gespeicherte Karte.
- **Öffnungsstatus** aus den Öffnungszeiten samt Ausnahmen in der Zeitzone des Restaurants
  berechnen, nicht aus dem gespeicherten `openNow`. `closedForNow` zählt nur frisch geladen.
- **Preise:** Euro mit Komma. Verbindlich ist der Preis im Shop, das steht beim Gericht.
- **Favoriten** speichern die Artikelnummer und den Namen. Verschwindet ein Artikel, bleibt der
  Favorit ausgegraut mit „derzeit nicht auf der Karte“.
- **Zahlung:** Externe Seiten (PayPal, Bank) müssen in der WebView funktionieren und zum Shop
  zurückführen. Die App liest und speichert keine Eingaben aus dem Shop. „Shop-Daten löschen“
  unter „Über“ entfernt Cookies und Anmeldung.
- **Reißt die Verbindung beim Bestellen ab,** lädt die App nichts selbst neu.

## Technik (Festlegungen des Entwurfs)

- Eigenes Repository, Arbeitsname **Mahlzeit** (`harbour-mahlzeit`), eigenes Icon, keine Logos.
- Reines QML mit Silica, `Sailfish.WebView` und LocalStorage. Rechen- und Filterlogik in
  JavaScript-Dateien ohne QML-Abhängigkeit, damit sie außerhalb des Telefons testbar ist.
- Sandbox an, nur die Rechte für Internet und WebView.
- Zuerst für das eigene Telefon, RPM über GitHub. Kein Harbour- oder OpenRepos-Eintrag; vor einer
  Veröffentlichung dort sollte das Restaurant gefragt werden.
- Oberfläche Deutsch, Texte in `qsTr()`. Bau als aarch64-RPM über GitHub Actions wie bei SailAuto.
- Tests gegen eine gespeicherte Kopie der echten Karte: Einlesen, doppelte Artikel, Suche,
  Allergenfilter, Preise, Öffnungszeiten (Donnerstag nur bis 14:30), kaputte Daten.

## Reihenfolge

0. **Hürde, vor jedem Bau.** Auf dem Telefon des Nutzers: Sailfish-Version notieren, `https://tasty.at`
   im Browser öffnen, zwei Gerichte über Direktlinks hinzufügen, zwischen Abholung und Lieferung
   wechseln, bis vor das Absenden gehen. Scheitert das an der Engine: Halt und beim Nutzer
   nachfragen. Vorschlag für diesen Fall: Sailfish aktualisieren, sonst den Shop in einem anderen
   Browser öffnen (Schritt 3 entfällt dann).
1. Daten laden, speichern, einlesen, mit Tests.
2. Speisekarte, Kategorie, Suche, Gericht.
3. Shop-Seite mit bleibendem Warenkorb.
4. Favoriten, Allergenfilter, Restaurant-Info, Cover.
5. RPM bauen und auf dem Telefon prüfen. Eine echte Bestellung löst nur der Nutzer selbst aus.

## Dem Umsetzer überlassen

Genaue Abstände und Symbole, Aufteilung der Dateien, Tabellen im LocalStorage, Icon-Entwurf.
