# valorant-store — plan

A small Windows app that shows the VALORANT daily store, and the night market while one is on, for one or more Riot accounts on one page. Players sign in on Riot's own login page; the app talks only to Riot and to the public valorant-api.com.

## v1.3 (2026-12-11)

### Accounts
- The first start opens Riot's sign-in page. Each account signs in in its own WebView2 profile (its own cookies), so its session survives restarts; "Stay signed in" on Riot's page skips the password next time.
- **+ Add account** (below the last account) opens Riot's sign-in page for another account. Signing in to an account that is already listed doesn't add it twice.
- Each account is headed by its Riot ID (game name and #tag), or "Riot account" until it is known.
- An account whose session has expired shows **Signed out.** with **Sign in**; the other accounts still load. If every account is signed out at start, the first one's sign-in page opens by itself.
- On a sign-in page (window title `Valorant Daily Store - Sign in (Esc to go back)`), Esc goes back to the store page. An account being added is dropped; a listed one keeps its page loaded, hidden, for the next try (reloaded if it is over 10 minutes old, as an old form may refuse to submit).
- **Remove**, clicked twice within 3 seconds (the first click turns it red: "Click again to remove"), forgets the account and deletes its profile, saved login included.
- Errors per account, each with **Retry**: "Couldn't reach Riot. Check your connection.", "Couldn't open Riot's sign-in page.", "Couldn't read the sign-in data.", "The store isn't available right now. Try again later.", "Something went wrong."

### Daily store
- Four cards a row per account: the skin's picture, name, VP price and a rarity dot at the bottom right (blue Select, green Deluxe, pink Premium, orange Exclusive, yellow Ultra). Prices line up across a row however the names wrap.
- At start, one loading screen ("Loading..." with moving dots) stays until every account has an answer; later, an account being loaded shows "Loading..." in its own place (the loading screen again when every account is).
- The window fits what it shows: 460×400 CSS px for the loading screen, 544×800 for a sign-in page, and for the store 920 wide and as tall as the accounts need, kept within the screen's work area. A maximized window is left alone.

### Night market
- While one is on, each account shows six cards face down under its daily store, with "Ends in 4d 12h" (or "5h 20m", "20m") at the right.
- Hovering over a face-down card shows its rarity's color. A click turns it over: the skin's picture and name, the price before the discount struck through, the discount (e.g. -33%), and the price.
- Turned cards stay turned the next time the app opens, until that night market ends (then they are forgotten).

### Skin names and rarity
- Names come in the first language of the Windows preferred languages list (Settings › Language, not the display language) when valorant-api.com has it: Arabic, Chinese (Traditional, Simplified), German, Spanish (Spain, Latin America), French, Indonesian, Italian, Japanese, Korean, Polish, Portuguese (Brazil), Russian, Thai, Turkish, Vietnamese; otherwise English. Unknown skins are "Unknown skin".
- Rarity comes from valorant-api.com's full skin list, downloaded once per game version and kept in `tiers.txt`. If it can't be downloaded, the last list is used and the next load tries again.

### Data
- Everything is in a `data` folder next to the exe: `accounts.txt` (each account's profile name, PUUID, game name and tag line), `revealed.txt` (turned night market cards), `tiers.txt`, and WebView2's folder `EBWebView\` with one profile per account. Deleting the folder signs out of everything; deleting the app's folder removes the app.
- Versions before the folder layout kept their data in `%LOCALAPPDATA%\ValorantStore`; the first run of a newer version moves it into `data`, logins included.
- Run from inside the zip (Explorer extracts it to a temp folder), the app asks to unzip first. If it can't write `data`, it asks to move the folder somewhere writable.
- Releases are `ValorantStore.zip`, holding one `ValorantStore` folder with `valorant-store.exe`.

## v1.4 (unreleased)

### App shell
- Browser behavior is off on the store page and the sign-in pages: no browser shortcuts (F5, Ctrl+R, Ctrl+P, Ctrl+F…; editing keys such as Ctrl+V still work), no DevTools, no page zoom or pinch zoom, no swipe navigation, no status bar, no file drops. Right-click opens a menu only in text fields (to paste into Riot's form).
- The store page can't be navigated away from or open new windows. If its process dies, it is loaded again.
- The exe carries version information; Task Manager shows it as "Valorant Daily Store".
- The window has a dark title bar and follows each monitor's DPI. Before the page is drawn it shows the page's background color.
- The store page is `src/ui.html`, embedded in the exe. It opens on its loading screen and tells the app when it is ready; the app then sends what to show. The page answers each `accounts` with its height, and again for a second after whenever its size changes (the window's new width can reach it a moment later).
- The page talks to the app in strings: a verb, then its fields on separate lines.
  - `ready`; `height\n<seq>\n<CSS px>`; `add`; `reveal\n<BonusOfferID>` (the page has already turned the card); `signin\n<profile>`; `retry\n<profile>`; `remove\n<profile>` (the page has already asked for the second click). `<profile>` is the account's WebView2 profile name (`""` for the first account of single-account versions).
  - From the app, JSON: `{type: 'loading'}`, or `{type: 'accounts', seq, accounts: [{profile, name, tag, state, error, items, night}]}` with `state` one of `loading`, `ready`, `signedout`, `failed`; `items` the daily store as `[{name, icon, tier, vp}]` (`tier` `#rrggbb` or empty, `vp` -1 when unknown); `night` null or `{left: <seconds>, cards: [{name, icon, tier, vp, id, base, off, open}]}`. A height report counts only if its `seq` is the last one sent.
