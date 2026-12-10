.pragma library
.import "Store.js" as Store

var SCOPE = "https://www.googleapis.com/auth/calendar.readonly"
var DEVICE_URL = "https://oauth2.googleapis.com/device/code"
var TOKEN_URL = "https://oauth2.googleapis.com/token"
var API = "https://www.googleapis.com/calendar/v3"

function form(o) {
    var p = []
    for (var k in o) p.push(encodeURIComponent(k) + "=" + encodeURIComponent(o[k]))
    return p.join("&")
}

function request(method, url, body, headers, cb) {
    var x = new XMLHttpRequest()
    x.onreadystatechange = function () {
        if (x.readyState !== 4) return
        var j = null
        try { j = JSON.parse(x.responseText) } catch (e) { j = null }
        cb(x.status, j)
    }
    x.open(method, url)
    for (var h in headers) x.setRequestHeader(h, headers[h])
    x.send(body)
}

function post(url, params, cb) {
    request("POST", url, form(params),
            { "Content-Type": "application/x-www-form-urlencoded" }, cb)
}

function clientId() { return Store.get("client_id", "") }
function clientSecret() { return Store.get("client_secret", "") }
function signedIn() { return Store.get("refresh_token", "") !== "" }

function signOut() {
    Store.set("refresh_token", "")
    Store.set("access_token", "")
    Store.set("expires_at", "")
}

// Step 1: ask Google for a code the user types at google.com/device
// cb(err, {user_code, verification_url, device_code, interval, expires_in})
function startDeviceFlow(cb) {
    post(DEVICE_URL, { client_id: clientId(), scope: SCOPE }, function (st, j) {
        if (st === 200 && j) cb(null, j)
        else cb((j && (j.error_description || j.error)) || ("HTTP " + st), null)
    })
}

// Step 2: poll. cb(state, info) with state "pending" | "slow" | "ok" | "error"
function pollDeviceFlow(deviceCode, cb) {
    post(TOKEN_URL, {
        client_id: clientId(), client_secret: clientSecret(), device_code: deviceCode,
        grant_type: "urn:ietf:params:oauth:grant-type:device_code"
    }, function (st, j) {
        if (st === 200 && j && j.access_token) {
            saveTokens(j)
            cb("ok", null)
        } else if (j && j.error === "authorization_pending") cb("pending", null)
        else if (j && j.error === "slow_down") cb("slow", null)
        else cb("error", (j && (j.error_description || j.error)) || ("HTTP " + st))
    })
}

function saveTokens(j) {
    Store.set("access_token", j.access_token)
    Store.set("expires_at", Date.now() + (j.expires_in - 60) * 1000)
    if (j.refresh_token) Store.set("refresh_token", j.refresh_token)
}

// cb(err, accessToken)
function token(cb) {
    var at = Store.get("access_token", "")
    if (at && Number(Store.get("expires_at", "0")) > Date.now()) { cb(null, at); return }
    var rt = Store.get("refresh_token", "")
    if (!rt) { cb("not signed in", null); return }
    post(TOKEN_URL, {
        client_id: clientId(), client_secret: clientSecret(),
        refresh_token: rt, grant_type: "refresh_token"
    }, function (st, j) {
        if (st === 200 && j && j.access_token) { saveTokens(j); cb(null, j.access_token) }
        else {
            if (j && j.error === "invalid_grant") signOut()
            cb((j && (j.error_description || j.error)) || ("HTTP " + st), null)
        }
    })
}

function api(path, query, cb) {
    token(function (err, at) {
        if (err) { cb(err, null); return }
        request("GET", API + path + "?" + form(query), null,
                { "Authorization": "Bearer " + at }, function (st, j) {
            if (st === 200) cb(null, j)
            else cb((j && j.error && j.error.message) || ("HTTP " + st), null)
        })
    })
}

function dayStart(t) {
    var d = new Date(t)
    return new Date(d.getFullYear(), d.getMonth(), d.getDate()).getTime()
}

function parseEvent(e, cal) {
    var allDay = !!(e.start && e.start.date)
    var s, en
    if (allDay) {
        var a = e.start.date.split("-"), b = (e.end && e.end.date ? e.end.date : e.start.date).split("-")
        s = new Date(+a[0], +a[1] - 1, +a[2]).getTime()
        en = new Date(+b[0], +b[1] - 1, +b[2]).getTime()
    } else {
        s = new Date(e.start.dateTime).getTime()
        en = new Date(e.end.dateTime).getTime()
    }
    return {
        id: e.id, title: e.summary || "(no title)", start: s, end: en, allDay: allDay,
        location: e.location || "", description: e.description || "",
        calendar: cal.summaryOverride || cal.summary || "",
        color: cal.backgroundColor || "#4285f4", day: dayStart(s), link: e.htmlLink || ""
    }
}

// Loads events of all selected calendars from now to now+days.
// cb(err, sortedEvents)
function loadAgenda(days, cb) {
    api("/users/me/calendarList", { minAccessRole: "reader" }, function (err, list) {
        if (err) { cb(err, null); return }
        var cals = (list.items || []).filter(function (c) { return c.selected !== false })
        if (!cals.length) { cb(null, []); return }
        var now = Date.now()
        var min = new Date(dayStart(now)).toISOString()
        var max = new Date(now + days * 86400000).toISOString()
        var all = [], pending = cals.length, firstErr = null
        cals.forEach(function (c) {
            api("/calendars/" + encodeURIComponent(c.id) + "/events", {
                timeMin: min, timeMax: max, singleEvents: "true",
                orderBy: "startTime", maxResults: 250
            }, function (e2, r) {
                if (e2) firstErr = firstErr || e2
                else (r.items || []).forEach(function (e) {
                    if (e.status !== "cancelled" && e.start) all.push(parseEvent(e, c))
                })
                if (--pending === 0) {
                    if (firstErr && !all.length) { cb(firstErr, null); return }
                    var today = dayStart(now)
                    all = all.filter(function (e) { return e.end > now || e.day >= today && e.allDay })
                    all.sort(function (a, b) { return a.start - b.start })
                    cb(null, all)
                }
            })
        })
    })
}
