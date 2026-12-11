# valorant-store

A tiny Windows app that shows your VALORANT daily store, and your night market when one is on. Log
in on Riot's own login page, and today's four skins appear with their names, pictures, VP prices
and rarity. Add more accounts and see all their stores on one page.

- **One folder, nothing installed.** A ~420 KB exe, and everything it saves goes in a `data`
  folder next to it. Delete the folder and the app is completely gone. No runtime to download
  (it uses the WebView2 that ships with Windows 11).
- **Your password never touches this app.** You type it into Riot's real login page.
- **Nothing is sent anywhere except Riot.** The app talks to Riot's own servers and to the public
  [valorant-api.com](https://valorant-api.com) for skin names, pictures and rarities. There is no
  server behind this app.
- The interface is in English. Skin names come in your first preferred language (Windows
  Settings > Language), or English if valorant-api.com doesn't offer it.

## Use

1. Download `ValorantStore.zip` from [Releases](../../releases), unzip it somewhere you can write
   to (Documents or Desktop, not Program Files), and run `valorant-store.exe` in the
   `ValorantStore` folder. Don't run it from inside the zip: it couldn't keep your logins.
2. Log in. Tick "Stay signed in" if you want to skip the password next time.
3. For another account, click **+ Add account** and log in with it. Each account gets its own
   row of four skins, all on one page.

- The small dot at a card's bottom right is the skin's rarity: blue Select, green Deluxe, pink
  Premium, orange Exclusive, yellow Ultra.
- **Night market:** while one is on, each account shows six cards face down under its daily
  store. Hovering over a card shows its rarity color; click it to turn it over and see the skin,
  its discount and price. Turned cards stay turned the next time you open the app, until that
  night market ends.
- **Remove** next to an account (click it twice) forgets the account and deletes its saved login.
- If an account's login has expired, it shows **Sign in**; the others still load.
- On a login page, press Esc to go back to the store page.

Windows SmartScreen may warn about an unknown publisher the first time, because the exe isn't
signed. Click "More info", then "Run anyway".

To sign out of everything, close the app and delete the `data` folder. To uninstall, delete the
whole `ValorantStore` folder.

Versions before the folder layout kept their data in `%LOCALAPPDATA%\ValorantStore`. The first
run of a newer version moves it into `data`, logins included.

**Requirements:** Windows 10 or 11 (x64) with the
[Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/).
Windows 11 already has it.

## How it works

1. Each account has its own WebView2 profile (its own cookies) in the `data` folder next to the
   exe. The list of accounts, with each one's profile name and Riot ID, is in `accounts.txt` there.
2. For every account, the app opens Riot's login page (`auth.riotgames.com`) in that profile,
   hidden. If the account is still signed in, Riot redirects straight back; if not, the account
   shows **Sign in** and the login page appears when you click it.
3. Riot redirects to `playvalorant.com` with an access token in the URL. The app reads the token
   from that URL and cancels the page load.
4. It uses the token to call Riot's entitlements, region and storefront endpoints, then looks up
   each skin on valorant-api.com in your preferred language. Accounts load in parallel.
5. Rarity is on valorant-api.com's full skin list, which the app downloads once per game version
   and keeps as `tiers.txt` in `data`. Night market cards you have turned over are listed in
   `revealed.txt` there.

All requests go through WinHTTP. The whole app is one file: [`src/main.cpp`](src/main.cpp).

## Build

You need Visual Studio 2022 or later, or just the Build Tools, with the
**Desktop development with C++** workload. Then run:

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

The script downloads the WebView2 SDK from nuget.org into `third_party\` the first time, then
builds `out\valorant-store.exe`, plus `out\ValorantStore.zip` (the exe in a `ValorantStore`
folder) for Releases. Running the exe from `out\` keeps its data in `out\data`.

The icon is `res/app.ico`. To redraw it, edit and run `py tools/make_icon.py` (needs Pillow).

## Disclaimer

This project is not affiliated with or endorsed by Riot Games. VALORANT is a trademark of Riot
Games, Inc.

Riot has no public store API. This app uses the same private endpoints as the game client, for
your own account on your own computer. Use it at your own risk, and don't build a public service
on top of it.
