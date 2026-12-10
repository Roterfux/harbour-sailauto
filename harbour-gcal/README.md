# GCal (harbour-gcal)

Read-only Google Calendar agenda for Sailfish OS. Pure QML, no C++.

- Lists the next 30 days of all selected calendars, grouped by day
- Event details, "open in browser", cover shows the next event
- Sign-in uses Google's OAuth **device flow**: the app shows a code, you enter it
  at google.com/device on any browser. No redirect handling, no embedded web view.

## Setup

Google requires your own OAuth client:

1. Google Cloud Console → enable **Google Calendar API**
2. Create credentials → OAuth client ID → type **TVs and Limited Input devices**
3. Add yourself as a test user on the consent screen (scope `calendar.readonly`)
4. In the app: pull-down → Account → paste client ID and secret → Sign in

Tokens are stored in the app's local storage. Not affiliated with Google.

## Build

```
sfdk -c target=SailfishOS-5.0.0.62-aarch64 build
```
