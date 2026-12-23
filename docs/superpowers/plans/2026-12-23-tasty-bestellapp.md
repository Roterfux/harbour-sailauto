# Mahlzeit (Bestell-App für tasty.at) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Sailfish-App, die die Speisekarte von tasty.at nativ zeigt und zum Bestellen das Gericht im Shop öffnet.

**Architecture:** Reines QML. Die Logik liegt in ES5-Dateien ohne QML-Bezug und wird mit Node gegen eine gespeicherte Karte getestet. Eine einzige, dauerhaft gehaltene WebView-Seite zeigt den Shop, damit Bestellart und Warenkorb erhalten bleiben.

**Tech Stack:** Qt 5.6 QML, Silica, `Sailfish.WebView 1.0`, `Sailfish.WebEngine 1.0`, `QtQuick.LocalStorage 2.0`, Node 22 (`node --test`, nur Tests), GitHub Actions mit `coderus/sailfishos-platform-sdk:5.2.0.15`.

**Spec:** `docs/superpowers/specs/2026-12-23-tasty-bestellapp-design.md`

## Global Constraints

- Neues Repository `harbour-mahlzeit`; Pfade unten sind relativ dazu. Spec und Plan ziehen mit um. In SailAuto wird kein Code geändert.
- Basisadresse immer `https://tasty.at`, nie `www`. Restaurant `635cfd2119d8ceffaa50773a`.
- Die App selbst lädt nur `/restaurants.json` und `/menu.json?property=635cfd2119d8ceffaa50773a`. Niemals `/api/`. Alles andere lädt nur die WebView für den Nutzer.
- Kein `runJavaScript` in der Shop-Seite: Die App klickt, liest und füllt dort nichts.
- `qml/js/*.js`: nur ES5 (Qt 5.6), erste Zeile `.pragma library`.
- Sandbox an, `Permissions=Internet;WebView`, `OrganizationName=org.roterfux`, `ApplicationName=harbour-mahlzeit`.
- Texte Deutsch in `qsTr()`. Preise `2,80 €`. Kein Logo und kein Bild des Restaurants.
- Pflichttexte: „Inoffizielle App, nicht vom Restaurant.“ · „Verbindlich ist der Preis im Shop.“ · „Angaben ohne Gewähr, im Restaurant nachfragen.“
- Tests und CI rufen tasty.at nie auf, sie nutzen die gespeicherte Kopie.

## Review Focus

1. Feiertage: `openingHours.exceptions` ist derzeit leer, das Format also unbekannt. Ist die Liste nicht leer, zeigt die App keinen berechneten Status, sondern „Öffnungszeiten bitte prüfen“ (Task 2).
2. Telefon in anderer Zeitzone oder Sommerzeit: Der Status gilt für Wien (Task 2).
3. Antwort mit Status 200, aber HTML (WLAN-Anmeldeseite): Die gespeicherte Karte bleibt (Task 1, 3).
4. Doppeltipp auf „Im Shop öffnen“: Es öffnet sich nur eine Shop-Seite (Task 5).
5. App wird während der Bezahlung in den Hintergrund gelegt (Bank-App): Die Seite wird bei der Rückkehr nicht neu geladen (Task 5).

## Dateien

| Datei | Aufgabe |
|---|---|
| `qml/js/Menu.js` | Karte einlesen, suchen, Preise, Allergene |
| `qml/js/Hours.js` | Öffnungsstatus in Wiener Zeit |
| `qml/js/Store.js` | LocalStorage: Karte, Favoriten |
| `qml/js/Api.js` | Laden per XMLHttpRequest |
| `qml/components/MenuData.qml` | hält den Zustand für alle Seiten |
| `qml/components/DishItem.qml` | Zeile eines Gerichts |
| `qml/pages/{Menu,Category,Dish,Shop,Info,Allergens,About}Page.qml` | Seiten |
| `qml/cover/CoverPage.qml`, `qml/harbour-mahlzeit.qml` | Cover, Start |
| `tests/load.js`, `tests/*.test.js`, `tests/fixtures/*.json` | Tests |

---

### Task 0: Hürde – läuft der Shop auf dem Telefon? (macht der Nutzer)

Task 1 bis 4 funktionieren auch ohne WebView. Task 5 beginnt nicht vor dem Ergebnis.

- [ ] Sailfish-Version notieren (Einstellungen → Über das Produkt).
- [ ] Im Sailfish-Browser `https://tasty.at/menu/635cfd2119d8ceffaa50773a` öffnen, Lieferung mit Adresse wählen.
- [ ] Im selben Tab `https://tasty.at/article/637783924b053cf4128e2aa3/635cfd2119d8ceffaa50773a` (Cola) öffnen, „Hinzufügen“. Danach dasselbe mit `6384ccb6e8cccfb2302341ec` (Bubble Tea Pfirsich).
- [ ] `https://tasty.at/cart` öffnen. Erwartet: beide Artikel, Bestellart Lieferung.
- [ ] Auf Abholung wechseln. Erwartet: 20 % Rabatt. Bis vor das Absenden gehen, dann abbrechen.
- [ ] Scheitert etwas: Halt und Nutzer fragen. Vorschlag: Sailfish aktualisieren, sonst Task 5 durch `Qt.openUrlExternally` ersetzen.

---

### Task 1: Grundgerüst und Karte einlesen

**Files:** Create `harbour-mahlzeit.pro`, `harbour-mahlzeit.desktop`, `rpm/harbour-mahlzeit.spec`, `package.json`, `qml/js/Menu.js`, `tests/load.js`, `tests/menu.test.js`, `tests/fixtures/menu.json`, `tests/fixtures/restaurants.json`

**Interfaces – Produces** (`Menu.js`):
- `parseMenu(text) -> {categories: [{name, dishIds}], dishes: {id: Dish}, notices: [string]}`, wirft `Error` bei ungültigen Daten
- `Dish = {id, name, description, pickup: number|null, delivery: number|null, regularPickup: number|null, isFrom: bool, allergens: [string], options: [{name, min, max, choices: [{name, extraPrice}]}]}`; Texte getrimmt
- `parseRestaurant(text) -> Restaurant` (das Element aus `restaurants[]` mit unserer ID), wirft bei Fehlen
- `formatPrice(number) -> string`, `optionHint(option) -> string`

- [ ] **Step 1: Gerüst.** `.pro` mit `CONFIG += sailfishapp_qml`; `.desktop` mit `Exec=sailfish-qml harbour-mahlzeit` und dem Sailjail-Abschnitt; Spec mit `BuildArch: noarch` (reines QML, läuft auf aarch64), `Requires: sailfishsilica-qt5`, `sailfish-components-webview-qt5`, `libsailfishapp-launcher`, `qt5-qtdeclarative-import-localstorageplugin`. `npm test` = `node --test tests/`.
- [ ] **Step 2: `tests/load.js`** mit `load(file, globals)`: Datei lesen, `.pragma`-Zeile entfernen, mit `acorn` (`ecmaVersion: 5`, einzige Dev-Abhängigkeit) prüfen, in `vm`-Kontext ausführen, Kontext zurückgeben. Fixtures: heutige `menu.json` und `restaurants.json` vom 23.12.2026 unverändert ablegen.
- [ ] **Step 3: Fehlschlagende Tests** (`m` = geparste Fixture)

```js
assert.equal(m.categories.length, 30);              // ohne die leere ABHOLAKTION-Kategorie
assert.equal(Object.keys(m.dishes).length, 181);
assert.deepEqual(m.notices, ['ABHOLAKTION: -20% WIRD AUTOMATISCH ABGEZOGEN']);
const cola = m.dishes['637783924b053cf4128e2aa3'];
assert.deepEqual([cola.pickup, cola.delivery, cola.regularPickup, cola.isFrom], [2.8, 3.5, 3.5, false]);
const pack = m.dishes['6377839c4b053cf4128e2fbf'];  // 3 klassische Pizzen
assert.deepEqual([pack.pickup, pack.delivery, pack.regularPickup, pack.isFrom], [37.5, 37.5, null, true]);
assert.equal(m.dishes['648dcaa431db3e50198a6429'].delivery, 40.5);
assert.equal(formatPrice(2.8), '2,80 €');
assert.equal(optionHint({min: 1, max: 1}), 'genau 1');
assert.equal(optionHint({min: 1, max: 3}), '1 bis 3');
assert.equal(optionHint({min: 0, max: 1}), 'höchstens 1');
assert.equal(optionHint({min: 0, max: 0}), 'optional');
for (const bad of ['<html>', '{}', '{"categories":[]}', 'null']) assert.throws(() => parseMenu(bad));
assert.throws(() => parseRestaurant('{"restaurants":[]}'));
```
  Zusätzlich: Fehlt einem Artikel `id`, `name` oder `prices`, wird nur er ausgelassen; bleibt kein Artikel, wirft `parseMenu`.
- [ ] **Step 4:** `npm test` → FAIL.
- [ ] **Step 5: `Menu.js` umsetzen.** Preis 0 mit Pflichtoptionen: Summe der `min` günstigsten Auswahlen jeder Option, `isFrom = true`. Preis 0 ohne Optionen: `notices` als `name + ': ' + description`. Kategorien ohne Gericht entfallen.
- [ ] **Step 6:** `npm test` → PASS. Commit.

### Task 2: Suche, Allergenfilter, Öffnungsstatus

**Files:** Modify `qml/js/Menu.js`, `tests/menu.test.js`. Create `qml/js/Hours.js`, `tests/hours.test.js`

**Interfaces – Produces:**
- `search(menu, query) -> [Dish]` (Name vor Beschreibung, je Artikel einmal, Reihenfolge der Karte)
- `allergenState(dish, codes) -> 'ok'|'hidden'|'noInfo'|'choiceNoInfo'`
- `filterDishes(dishes, codes) -> {ok: [Dish], unclear: [Dish]}`
- `status(restaurant, nowMs, isFresh) -> {state: 'open'|'closed'|'check', text: string}`

- [ ] **Step 1: Fehlschlagende Tests**

```js
assert.equal(search(m, 'PIZZA').length, search(m, ' pizza ').length);
assert.equal(new Set(search(m, 'bubble').map(d => d.id)).size, 3);
assert.equal(search(m, 'gibtsnicht').length, 0);
const all = Object.values(m.dishes), n = s => all.filter(d => allergenState(d, ['G']) === s).length;
assert.deepEqual([n('hidden'), n('noInfo'), n('choiceNoInfo'), n('ok')], [123, 42, 15, 1]);
assert.equal(filterDishes(all, []).ok.length, 181);
assert.equal(filterDishes(all, []).unclear.length, 0);

const at = (iso, fresh = true) => status(r, Date.parse(iso), fresh);
assert.equal(at('2026-12-24T13:29:00Z').state, 'open');    // Do 14:29 Wien, Winter
assert.equal(at('2026-12-24T13:30:00Z').state, 'closed');
assert.equal(at('2026-07-02T12:29:00Z').state, 'open');    // Do 14:29 Wien, Sommer
assert.equal(at('2026-07-02T12:30:00Z').state, 'closed');
assert.equal(at('2026-12-23T18:00:00Z').text, 'Geöffnet bis 22:00');
assert.equal(at('2026-12-23T08:00:00Z').text, 'Öffnet um 11:00');
assert.equal(at('2026-12-23T21:30:00Z').text, 'Geschlossen, öffnet morgen um 11:00');
```
  Weitere Fälle mit geänderter Kopie: `exceptions: [{}]` → `check`, „Öffnungszeiten bitte prüfen“; `closedForNow: true` → frisch `closed`, „Derzeit geschlossen“, nicht frisch wird es ignoriert; `18:00`–`02:00` ist um 01:00 offen; kein offener Tag → „Geschlossen“. Alle Tests zusätzlich mit `TZ=America/New_York npm test`.
- [ ] **Step 2:** `npm test` → FAIL.
- [ ] **Step 3: Umsetzen.** `'hidden'` geht vor allem anderen; dann `noInfo` bei leeren `allergens`; dann `choiceNoInfo`, wenn Optionen vorhanden sind. Qt 5.6 kennt keine Zeitzonen in JS, daher: Wien = UTC+1, und UTC+2 vom letzten Sonntag im März 01:00 UTC bis zum letzten Sonntag im Oktober 01:00 UTC. Nur `getUTC*` verwenden.
- [ ] **Step 4:** Beide Testläufe → PASS. Commit.

### Task 3: Laden und Speichern

**Files:** Create `qml/js/Store.js`, `qml/js/Api.js`, `qml/components/MenuData.qml`, `tests/api.test.js`

**Interfaces – Produces:**
- `Api.fetch(Xhr, url, cb)` ruft genau einmal `cb(error|null, text)`; `Api.isStale(savedAtMs, nowMs) -> bool`
- `Store.init(LocalStorage)`, `saveMenu(menuText, restaurantText, savedAtMs)`, `loadMenu() -> {menuText, restaurantText, savedAt}|null`, `favorites() -> [{id, name}]`, `setting(key) -> string|null`, `setSetting(key, value)`, `setFavorite(id, name, on)`
- `MenuData.qml`, in `harbour-mahlzeit.qml` als `menuData`: `menu`, `restaurant`, `savedAt`, `loading`, `error`, `fresh`, `favorites`, `allergenFilter` (Codes, gespeichert über `Store.setting(key)` und `Store.setSetting(key, value)`), `refresh()`, `toggleFavorite(dish)`, `isFavorite(id)`

- [ ] **Step 1: Fehlschlagende Tests** mit nachgebautem `Xhr`: Status 200 → Text; 500, Netzfehler und Zeitüberschreitung → Fehler, je genau ein Aufruf. `isStale` bei 59 min `false`, bei 61 min `true`, bei Zeitpunkt in der Zukunft `true`.
- [ ] **Step 2:** `npm test` → FAIL.
- [ ] **Step 3: Umsetzen.** Zeitlimit 20 s über einen QML-`Timer`, der `abort()` auslöst (Qt 5.6 kennt `xhr.timeout` nicht). `refresh()` lädt beide Dateien, liest **beide** ein und speichert erst dann in einer Transaktion. Bei jedem Fehler bleiben Karte und Speicher, nur `error` wird gesetzt. Läuft schon ein Abruf, tut `refresh()` nichts. Beim Start: gespeicherte Karte zeigen, dann `refresh()`, falls veraltet.
- [ ] **Step 4:** `npm test` → PASS. Commit.

### Task 4: Speisekarte, Suche, Gericht, Favoriten, Allergene, Info, Cover

**Files:** Create alle Seiten außer `ShopPage.qml`, `DishItem.qml`, `CoverPage.qml`, `harbour-mahlzeit.qml`, Icons 86/108/128/172, `.github/workflows/build.yml`

**Interfaces – Consumes:** `menuData`, `Menu.js`, `Hours.js`. **Produces:** `openShop(dishId)` in `harbour-mahlzeit.qml` (leere ID = Warenkorb), bis Task 5 mit `Qt.openUrlExternally`.

- [ ] **Step 1: `MenuPage`:** Status, `SearchField`, Hinweise (`notices`), Favoriten, Kategorien mit Anzahl. Ab 2 Zeichen ersetzen Treffer die Kategorien. Zeile „Stand: 23.12.2026, 11:00“, wenn nicht frisch geladen. Ohne Karte: `ViewPlaceholder` mit Fehlertext und Knopf „Erneut versuchen“. PullDownMenu: Über, Restaurant-Info, Allergenfilter, Warenkorb im Shop, Aktualisieren.
- [ ] **Step 2: `CategoryPage`/`DishItem`:** Name, Preise, Stern; bei aktivem Filter unten Abschnitt „Unklar“ mit „keine Allergenangabe“ bzw. „Auswahl ohne Allergenangabe“. Suche und Favoriten nutzen denselben Filter.
- [ ] **Step 3: `DishPage`:** Beschreibung, Preise („ab“ bei `isFrom`; regulärer Preis klein, wenn höher), Allergene ausgeschrieben laut `allergenLegend` (dafür `menu.legend` in `parseMenu` ergänzen und testen), Extras mit `optionHint` und Aufpreis, zwei Pflichttexte, Knopf „Im Shop öffnen“.
- [ ] **Step 4: Favoriten:** Fehlt der Artikel in der Karte, Zeile ausgegraut mit „derzeit nicht auf der Karte“, entfernbar über das Kontextmenü.
- [ ] **Step 5: Übrige Seiten:** Allergenfilter (`TextSwitch` je Code), Info laut Spec (Telefon mit `tel:`, Satz „Welches Liefergebiet gilt, prüft der Shop.“), Über, Cover mit Name und Status. Der Status wird jede Minute neu berechnet, solange die App sichtbar ist.
- [ ] **Step 6: CI:** Bei jedem Push `npm ci && npm test`, danach RPM-Bau wie in SailAuto (`mb2 -t SailfishOS-5.2.0.15-aarch64 build`), RPM als Artefakt. Vorab-Release nur von `main`.
- [ ] **Step 7: Prüfen:** CI grün. Auf dem Telefon: Karte lädt; Flugmodus und Neustart zeigen „Stand: …“; Suche „pizza“; Filter G; Favorit übersteht Neustart. Commit.

### Task 5: Shop-Seite

**Files:** Create `qml/pages/ShopPage.qml`. Modify `qml/js/Menu.js`, `tests/menu.test.js`, `qml/harbour-mahlzeit.qml`, `qml/pages/AboutPage.qml`

**Interfaces – Produces:** `Menu.shopUrl(kind, dishId)`; `ShopPage.open(dishId)`; `openShop(dishId)` öffnet jetzt die Shop-Seite

- [ ] **Step 1: Fehlschlagender Test**

```js
assert.equal(shopUrl('menu'), 'https://tasty.at/menu/635cfd2119d8ceffaa50773a');
assert.equal(shopUrl('cart'), 'https://tasty.at/cart');
assert.equal(shopUrl('dish', 'abc'), 'https://tasty.at/article/abc/635cfd2119d8ceffaa50773a');
```
- [ ] **Step 2:** FAIL, umsetzen, PASS.
- [ ] **Step 3: `ShopPage`:** `WebViewPage` mit `WebView`. Einmal per `createObject(appWindow)` erzeugt und als Objekt auf den `pageStack` gelegt, damit der Stack sie beim Zurückgehen nicht zerstört. `openShop` tut nichts, wenn sie schon oben liegt oder `pageStack.busy` ist.
- [ ] **Step 4: Erstes Öffnen je App-Start:** `shopUrl('menu')` laden, unten Leiste „Abholung oder Lieferung wählen“ mit Knopf „Weiter zum Gericht“ bzw. „Weiter zum Warenkorb“. Der Knopf lädt das Ziel und blendet die Leiste bis zum App-Ende aus. Danach laden Gerichte direkt.
- [ ] **Step 5: Verhalten:** `url` wird nur in `open()` und durch „Neu laden“ im Menü gesetzt, nie bei Rückkehr in den Vordergrund oder nach Netzfehlern. „Neu laden“ fragt auf Seiten unter `/cart` vorher nach. Bei `crashed` ein Hinweis mit „Neu laden“.
- [ ] **Step 6: „Shop-Daten löschen“** in `AboutPage` mit `RemorsePopup`: `WebEngine.notifyObservers("clear-private-data", "cookies-and-site-data")`, dasselbe mit `"cache"`; danach Shop-Seite zerstören, damit wieder nach der Bestellart gefragt wird.
- [ ] **Step 7: Auf dem Telefon prüfen:** Lieferung wählen, zwei Gerichte über die native Karte hinzufügen, beide liegen im Warenkorb. Doppeltipp öffnet nur eine Seite. An der Kasse App wechseln und zurück: gleiche Seite, Eingaben noch da. PayPal öffnen und abbrechen führt zum Shop zurück. Daten löschen leert den Warenkorb. Nichts absenden. Commit.

### Task 6: Abnahme

- [ ] README: Zweck, „Inoffizielle App, nicht vom Restaurant.“, Installation, Tests.
- [ ] Die Liste „Darf nicht passieren“ der Spec einzeln prüfen; `grep -rnE "runJavaScript|/api/|www\.tasty" qml/` liefert nichts.
- [ ] Version 0.1.0, RPM aus CI auf dem Telefon installieren.
- [ ] Die erste echte Bestellung löst nur der Nutzer aus, wenn er wirklich bestellen will.
