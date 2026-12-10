.pragma library
.import QtQuick.LocalStorage 2.0 as LS

function db() {
    var d = LS.LocalStorage.openDatabaseSync("harbour-gcal", "1.0", "settings", 100000)
    d.transaction(function (tx) {
        tx.executeSql("CREATE TABLE IF NOT EXISTS kv (k TEXT PRIMARY KEY, v TEXT)")
    })
    return d
}

function get(key, def) {
    var out = def
    db().readTransaction(function (tx) {
        var r = tx.executeSql("SELECT v FROM kv WHERE k=?", [key])
        if (r.rows.length > 0) out = r.rows.item(0).v
    })
    return out
}

function set(key, value) {
    db().transaction(function (tx) {
        if (value === undefined || value === null || value === "")
            tx.executeSql("DELETE FROM kv WHERE k=?", [key])
        else
            tx.executeSql("INSERT OR REPLACE INTO kv (k, v) VALUES (?, ?)", [key, String(value)])
    })
}
