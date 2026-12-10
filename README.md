# valorant-store

A tiny Windows app that shows your VALORANT daily store. Log in on Riot's own login page, and
today's four skins appear with their names, pictures and VP prices.

- **One ~300 KB exe.** No installer, no runtime to download (it uses the WebView2 that ships
  with Windows 11).
- **Your password never touches this app.** You type it into Riot's real login page.
- **Nothing is sent anywhere except Riot.** The app talks to Riot's own servers and to the public
  [valorant-api.com](https://valorant-api.com) for skin names and pictures. There is no server
  behind this app.
- Skin names come in your first preferred language (Windows Settings > Language), or English if
  valorant-api.com doesn't offer it. Error messages are in Traditional Chinese.

## Use

1. Download `valorant-store.exe` from [Releases](../../releases) and double-click it.
2. Log in. Tick "Stay signed in" if you want to skip the password next time.

Windows SmartScreen may warn about an unknown publisher the first time, because the exe isn't
signed. Click "More info", then "Run anyway".

To sign out, delete `%LOCALAPPDATA%\ValorantStore`.

**Requirements:** Windows 10 or 11 (x64) with the
[Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/).
Windows 11 already has it.

## How it works

1. Opens Riot's login page (`auth.riotgames.com`) in an embedded WebView2 window.
2. After you log in, Riot redirects to `playvalorant.com` with an access token in the URL. The app
   reads the token from that URL and cancels the page load.
3. It uses the token to call Riot's entitlements, region and storefront endpoints, then looks up
   each skin on valorant-api.com in your preferred language.

All requests go through WinHTTP. The whole app is one file: [`src/main.cpp`](src/main.cpp).

## Build

You need Visual Studio 2022 or later, or just the Build Tools, with the
**Desktop development with C++** workload. Then run:

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

The script downloads the WebView2 SDK from nuget.org into `third_party\` the first time, then
builds `out\valorant-store.exe`.

The icon is `res/app.ico`. To redraw it, edit and run `py tools/make_icon.py` (needs Pillow).

## Disclaimer

This project is not affiliated with or endorsed by Riot Games. VALORANT is a trademark of Riot
Games, Inc.

Riot has no public store API. This app uses the same private endpoints as the game client, for
your own account on your own computer. Use it at your own risk, and don't build a public service
on top of it.
