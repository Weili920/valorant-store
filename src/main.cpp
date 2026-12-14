// valorant-store: show today's VALORANT daily store, and the night market when one is on, for one
// or more Riot accounts. Each account signs in on Riot's own login page in its own WebView2
// profile, so its session survives restarts. The store page is src/ui.html (embedded); this file
// signs in, asks Riot and valorant-api.com, and tells the page what to show. Parsing what comes
// back is in core.h.
// Runs locally against the player's own accounts; tokens never leave this process except to Riot.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>
#include <wrl.h>
#undef GetObject  // windows.h macro would rename JsonValue::GetObject

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.System.UserProfile.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <cwchar>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "WebView2.h"
#include "core.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using core::Item;
using core::JsonArray;
using core::JsonObject;
using core::JsonValueType;
using core::NightOffer;
using core::Rows;

namespace {

constexpr wchar_t kAuthorizeUrl[] =
    L"https://auth.riotgames.com/authorize"
    L"?redirect_uri=https%3A%2F%2Fplayvalorant.com%2Fopt_in"
    L"&client_id=play-valorant-web-prod&response_type=token%20id_token"
    L"&nonce=1&scope=account%20openid";
constexpr wchar_t kRedirect[] = L"https://playvalorant.com/opt_in";
constexpr wchar_t kRiotUa[] = L"RiotClient/63.0.9.4909983.4789131 rso-auth (Windows;10;;Professional, x64)";
// base64 of the PC/Windows platform JSON the game client sends.
constexpr wchar_t kClientPlatform[] =
    L"eyJwbGF0Zm9ybVR5cGUiOiAiUEMiLCAicGxhdGZvcm1PUyI6ICJXaW5kb3dzIiwgInBsYXRmb3JtT1NWZXJzaW9uIjog"
    L"IjEwLjAuMTkwNDIuMS4yNTYuNjRiaXQiLCAicGxhdGZvcm1DaGlwc2V0IjogIlVua25vd24ifQ==";
constexpr wchar_t kFallbackVersion[] = L"release-10.00-shipping-0-0000000";
constexpr wchar_t kAppName[] = L"Valorant Daily Store";
constexpr wchar_t kViewProfile[] = L"view";  // the store page's own profile; never signs in
constexpr int kUiResource = 2;               // res/app.rc: src/ui.html
constexpr UINT WM_APP_RUN = WM_APP + 1;
constexpr COLORREF kBg = RGB(14, 16, 20);    // the page's background (ui.html's body)
// Client sizes in CSS pixels: the loading screen, the sign-in page, and the store page's width
// (four cards a row).
constexpr int kLoadW = 460, kLoadH = 400, kLoginW = 544, kLoginH = 800, kPageW = 920;

// ---------- HTTP (WinHTTP; Schannel's TLS passes Riot's Cloudflare without tweaks) ----------
struct Resp {
  DWORD status = 0;
  std::string body;
};

class Http {
 public:
  Http() {
    s_ = WinHttpOpen(kRiotUa, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (s_) {
      WinHttpSetTimeouts(s_, 15000, 15000, 15000, 15000);
      DWORD dec = WINHTTP_DECOMPRESSION_FLAG_ALL;
      WinHttpSetOption(s_, WINHTTP_OPTION_DECOMPRESSION, &dec, sizeof dec);
    }
  }
  ~Http() {
    if (s_) WinHttpCloseHandle(s_);
  }
  Http(const Http&) = delete;
  Http& operator=(const Http&) = delete;

  Resp Send(const wchar_t* method, const std::wstring& host, const std::wstring& path,
            const std::wstring& headers = L"", const std::string& body = "") const {
    Resp r;
    if (!s_) return r;
    HINTERNET c = WinHttpConnect(s_, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET q = c ? WinHttpOpenRequest(c, method, path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (q &&
        WinHttpSendRequest(q, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                           (DWORD)-1L,
                           body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                           (DWORD)body.size(), (DWORD)body.size(), 0) &&
        WinHttpReceiveResponse(q, nullptr)) {
      DWORD size = sizeof r.status;
      WinHttpQueryHeaders(q, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &r.status, &size, WINHTTP_NO_HEADER_INDEX);
      for (DWORD n = 0; WinHttpQueryDataAvailable(q, &n) && n > 0;) {
        size_t at = r.body.size();
        r.body.resize(at + n);
        DWORD got = 0;
        if (!WinHttpReadData(q, r.body.data() + at, n, &got)) {
          r.body.resize(at);
          break;
        }
        r.body.resize(at + got);
      }
    }
    if (q) WinHttpCloseHandle(q);
    if (c) WinHttpCloseHandle(c);
    return r;
  }

 private:
  HINTERNET s_ = nullptr;
};

// ---------- files ----------
// Everything the app keeps (WebView2 profiles with the login sessions, and the text files below)
// lives in `data` next to the exe, so deleting the app's folder removes it all.
std::wstring DataDir() {
  static const std::wstring dir = [] {
    std::wstring exe(32768, L'\0');
    exe.resize(GetModuleFileNameW(nullptr, exe.data(), (DWORD)exe.size()));
    return exe.substr(0, exe.find_last_of(L'\\')) + L"\\data";
  }();
  return dir;
}

// A UTF-8 text file in the data folder as rows (core::ParseRows); empty if it's missing.
// (Win32 file calls rather than iostreams, which would add ~100 KB to the exe.)
Rows ReadRows(const wchar_t* name) {
  HANDLE f = CreateFileW((DataDir() + L"\\" + name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return {};
  std::string text;
  char buf[4096];
  for (DWORD got = 0; ReadFile(f, buf, sizeof buf, &got, nullptr) && got > 0;) text.append(buf, got);
  CloseHandle(f);
  return core::ParseRows(core::Wide(text));
}

void WriteRows(const wchar_t* name, const Rows& rows) {
  const std::string out = core::Utf8(core::JoinRows(rows));
  CreateDirectoryW(DataDir().c_str(), nullptr);
  HANDLE f = CreateFileW((DataDir() + L"\\" + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  DWORD wrote = 0;
  WriteFile(f, out.data(), (DWORD)out.size(), &wrote, nullptr);
  CloseHandle(f);
}

// ---------- store ----------
// Rarity colors by skin level, from valorant-api.com's full skin list (~0.5 MB gzipped), once per
// game version `ver`. tiers.txt keeps the result: the version, then one "level uuid<TAB>color" per
// line. Safe to call from several threads.
std::shared_ptr<const core::TierMap> Tiers(const Http& http, const std::wstring& ver) {
  static std::mutex mu;
  static std::shared_ptr<const core::TierMap> kept;
  static std::wstring keptVer;
  std::lock_guard lock(mu);
  if (kept && keptVer == ver) return kept;
  const Rows rows = ReadRows(L"tiers.txt");
  const bool haveFile = !rows.empty() && !rows[0].empty();
  if (haveFile && (rows[0][0] == ver || ver == kFallbackVersion)) {
    kept = std::make_shared<const core::TierMap>(core::TiersFrom(rows));
    keptVer = ver;
    return kept;
  }

  auto skinsF = std::async(std::launch::async, [&] { return http.Send(L"GET", L"valorant-api.com", L"/v1/weapons/skins"); });
  const auto colors = core::TierColors(http.Send(L"GET", L"valorant-api.com", L"/v1/contenttiers").body);
  core::TierMap m = core::LevelTiers(skinsF.get().body, colors);
  if (m.empty()) {  // couldn't fetch: an older list beats none, and the next load tries again
    return std::make_shared<const core::TierMap>(haveFile ? core::TiersFrom(rows) : core::TierMap{});
  }
  Rows out{{ver}};
  for (const auto& [level, color] : m) out.push_back({level, color});
  WriteRows(L"tiers.txt", out);
  kept = std::make_shared<const core::TierMap>(std::move(m));
  keptVer = ver;
  return kept;
}

// valorant-api.com language for skin names, from the top of the user's preferred languages in
// Windows Settings (not the display language: that can be English with Chinese preferred).
// Call on a WinRT-initialized thread.
std::wstring SkinLanguage() {
  std::wstring loc;  // BCP-47, e.g. zh-Hant-TW
  try {
    auto langs = winrt::Windows::System::UserProfile::GlobalizationPreferences::Languages();
    if (langs.Size() > 0) loc = langs.GetAt(0);
  } catch (...) {
  }
  return core::SkinLanguageFor(loc);
}

// One account's store, or why it couldn't be had.
struct Result {
  std::wstring error;  // empty on success
  std::wstring puuid, name, tag;
  std::vector<Item> items;
  std::vector<NightOffer> night;  // empty when there's no night market
  std::time_t nightEnd = 0;
};

Result FetchStore(const std::wstring& access, const std::wstring& idToken) {
  const std::wstring relogin = L"Couldn't read the sign-in data.";
  const std::wstring puuid = core::PuuidOf(access);
  if (puuid.empty()) return {relogin};

  Http http;
  const std::wstring auth = L"Authorization: Bearer " + access + L"\r\nContent-Type: application/json\r\n";
  // The three token-side calls don't depend on each other: run them at once.
  auto entF = std::async(std::launch::async, [&] {
    return http.Send(L"POST", L"entitlements.auth.riotgames.com", L"/api/token/v1", auth, "{}");
  });
  auto geoF = std::async(std::launch::async, [&] {
    return http.Send(L"PUT", L"riot-geo.pas.si.riotgames.com", L"/pas/v1/product/valorant", auth,
                     "{\"id_token\":\"" + core::Utf8(idToken) + "\"}");
  });
  auto verF = std::async(std::launch::async,
                         [&] { return http.Send(L"GET", L"valorant-api.com", L"/v1/version"); });
  const std::wstring ent = core::Str(core::Parse(entF.get().body), L"entitlements_token");
  const std::wstring region = core::Str(core::Obj(core::Parse(geoF.get().body), L"affinities"), L"live");
  std::wstring ver = core::Str(core::Obj(core::Parse(verF.get().body), L"data"), L"riotClientVersion");
  if (ent.empty()) return {relogin};
  if (ver.empty()) ver = kFallbackVersion;

  const std::wstring pd = auth + L"X-Riot-Entitlements-JWT: " + ent +
                          L"\r\nX-Riot-ClientPlatform: " + kClientPlatform +
                          L"\r\nX-Riot-ClientVersion: " + ver + L"\r\n";
  const std::wstring pdHost = L"pd." + core::ShardOf(region) + L".a.pvp.net";
  // Riot ID for the page header, alongside the store call.
  auto nameF = std::async(std::launch::async, [&] {
    return http.Send(L"PUT", pdHost, L"/name-service/v2/players", pd, "[\"" + core::Utf8(puuid) + "\"]");
  });
  // Rarity colors (usually from tiers.txt) alongside too.
  auto tiersF = std::async(std::launch::async, [&] { return Tiers(http, ver); });
  Resp store = http.Send(L"POST", pdHost, L"/store/v3/storefront/" + puuid, pd, "{}");
  core::Storefront front;
  if (store.status != 200 || !core::ParseStorefront(store.body, front))
    return {L"The store isn't available right now. Try again later."};

  Result r;
  r.items = std::move(front.items);
  r.night = std::move(front.night);
  if (!r.night.empty()) r.nightEnd = std::time(nullptr) + (std::time_t)front.nightLeft;

  // Names and pictures: one small lookup per skin, all at once.
  std::vector<Item*> all;
  for (auto& it : r.items) all.push_back(&it);
  for (auto& n : r.night) all.push_back(&n);
  const std::wstring lang = SkinLanguage();
  std::vector<std::future<Resp>> skins;
  for (const Item* it : all) {
    skins.push_back(std::async(std::launch::async, [&http, &lang, id = it->uuid] {
      return http.Send(L"GET", L"valorant-api.com", L"/v1/weapons/skinlevels/" + id + L"?language=" + lang);
    }));
  }
  const auto tiers = tiersF.get();
  for (size_t i = 0; i < all.size(); ++i) {
    JsonObject data = core::Obj(core::Parse(skins[i].get().body), L"data");
    all[i]->name = core::Str(data, L"displayName");
    all[i]->icon = core::Str(data, L"displayIcon");
    if (all[i]->name.empty()) all[i]->name = L"Unknown skin";
    auto t = tiers->find(core::Lower(all[i]->uuid));
    if (t != tiers->end()) all[i]->tier = t->second;
  }

  r.puuid = puuid;
  JsonArray names = core::ParseArr(nameF.get().body);
  if (names && names.Size() > 0 && names.GetAt(0).ValueType() == JsonValueType::Object) {
    JsonObject me = names.GetAt(0).GetObject();
    r.name = core::Str(me, L"GameName");
    r.tag = core::Str(me, L"TagLine");
  }
  return r;
}

// ---------- accounts ----------
enum class State { Loading, Ready, SignedOut, Failed };

struct Account {
  std::wstring profile;           // WebView2 profile; "" is the default one (single-account versions)
  std::wstring puuid, name, tag;  // remembered in accounts.txt
  bool saved = false;             // false while being added: not listed until it signs in
  State state = State::Loading;
  std::wstring error;             // when Failed
  std::vector<Item> items;        // when Ready
  std::vector<NightOffer> night;  // when Ready and a night market is on
  std::time_t nightEnd = 0;
  // Riot's sign-in page in this profile: open while waiting for tokens, hidden unless signing in.
  ComPtr<ICoreWebView2Controller> auth;
  unsigned authSeq = 0;    // bumped per attempt; callbacks from an older attempt are ignored
  bool awaiting = false;   // auth is open and hasn't handed over tokens yet
  ULONGLONG loadedAt = 0;  // when auth last finished loading a page
};

HWND g_hwnd = nullptr;
ComPtr<ICoreWebView2Environment10> g_env;
ComPtr<ICoreWebView2Controller> g_viewCtl;  // the store page
ComPtr<ICoreWebView2> g_view;
std::vector<std::unique_ptr<Account>> g_accounts;  // in display order
Account* g_signingIn = nullptr;  // whose sign-in page is on screen
bool g_loginOpening = false;     // a sign-in page is being created to go on screen
bool g_settled = false;          // every account has had its first answer
bool g_pageLoaded = false;       // the store page has loaded: nothing may navigate it away
bool g_pageReady = false;        // the store page said "ready": it takes messages
bool g_showingLoading = true;    // the page is on its loading screen (where it opens)
unsigned g_pageSeq = 0;  // id of what the page shows; its height report must carry it

// Run straight from inside a zip, Explorer copies the exe to a temp folder that gets cleaned up.
bool InTempDir() {
  wchar_t tmp[MAX_PATH + 1], full[32768];
  if (!GetTempPathW(MAX_PATH + 1, tmp)) return false;
  const DWORD n = GetLongPathNameW(tmp, full, 32768);  // TEMP may be in 8.3 form
  return n > 0 && n < 32768 && _wcsnicmp(DataDir().c_str(), full, n) == 0;
}

// Makes the data folder; on first run it takes over the data of versions that kept it in
// %LOCALAPPDATA%\ValorantStore, logins included. False if the folder can't be made.
bool PrepareDataDir() {
  const std::wstring dir = DataDir();
  if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
  if (!CreateDirectoryW(dir.c_str(), nullptr)) return false;
  PWSTR base = nullptr;
  std::wstring old;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) old = std::wstring(base) + L"\\ValorantStore";
  CoTaskMemFree(base);
  if (old.empty() || GetFileAttributesW(old.c_str()) == INVALID_FILE_ATTRIBUTES) return true;
  // Move its contents (works across drives); both lists end in a double null.
  const std::wstring from = old + L"\\*" + L'\0', to = dir + L'\0';
  SHFILEOPSTRUCTW op{};
  op.wFunc = FO_MOVE;
  op.pFrom = from.c_str();
  op.pTo = to.c_str();
  op.fFlags = FOF_NO_UI;
  if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) RemoveDirectoryW(old.c_str());
  return true;
}

// accounts.txt: one line per account, tab-separated: profile, puuid, game name, tag line.
void LoadAccounts() {
  if (GetFileAttributesW((DataDir() + L"\\accounts.txt").c_str()) == INVALID_FILE_ATTRIBUTES) {
    // first run, or a single-account version, whose login is in the default profile
    g_accounts.push_back(std::make_unique<Account>());
    g_accounts.back()->saved = true;
    return;
  }
  for (const auto& row : ReadRows(L"accounts.txt")) {
    auto a = std::make_unique<Account>();
    a->saved = true;
    std::wstring* fields[] = {&a->profile, &a->puuid, &a->name, &a->tag};
    for (size_t i = 0; i < row.size() && i < 4; ++i) *fields[i] = row[i];
    g_accounts.push_back(std::move(a));
  }
}

void SaveAccounts() {
  Rows rows;
  for (const auto& a : g_accounts)
    if (a->saved) rows.push_back({a->profile, a->puuid, a->name, a->tag});
  WriteRows(L"accounts.txt", rows);
}

// Night market cards already turned over, as "puuid<TAB>BonusOfferID"; kept in revealed.txt.
std::set<std::wstring> g_revealed;

void LoadRevealed() {
  for (const auto& row : ReadRows(L"revealed.txt"))
    if (row.size() == 2) g_revealed.insert(row[0] + L"\t" + row[1]);
}

void SaveRevealed() {
  Rows rows;
  for (const auto& k : g_revealed) {
    const size_t tab = k.find(L'\t');
    rows.push_back({k.substr(0, tab), k.substr(tab + 1)});
  }
  WriteRows(L"revealed.txt", rows);
}

bool Revealed(const Account& a, const NightOffer& n) { return g_revealed.count(a.puuid + L"\t" + n.id) > 0; }

// Forgets `puuid`'s turned cards that aren't in `night`: those of a market that has ended.
void PruneRevealed(const std::wstring& puuid, const std::vector<NightOffer>& night) {
  if (core::Prune(g_revealed, puuid, night)) SaveRevealed();
}

Account* Find(const std::wstring& profile) {
  for (const auto& a : g_accounts)
    if (a->profile == profile) return a.get();
  return nullptr;
}

// The account behind `profile`, if `seq` is still its current sign-in attempt.
Account* Live(const std::wstring& profile, unsigned seq) {
  Account* a = Find(profile);
  return a && a->authSeq == seq ? a : nullptr;
}

void Erase(Account* a) {
  if (g_signingIn == a) g_signingIn = nullptr;
  g_accounts.erase(std::remove_if(g_accounts.begin(), g_accounts.end(),
                                  [a](const auto& p) { return p.get() == a; }),
                   g_accounts.end());
}

// A deleted profile's name stays taken until the browser exits, so never hand one out twice.
std::wstring NewProfileName() {
  static long long last = 0;
  std::wstring p;
  do {
    last = std::max<long long>(last + 1, std::time(nullptr));
    p = L"acc-" + std::to_wstring(last);
  } while (Find(p));
  return p;
}

// ---------- UI ----------
void Fatal(const wchar_t* msg) { MessageBoxW(g_hwnd, msg, kAppName, MB_ICONERROR); }

constexpr wchar_t kNeedRuntime[] =
    L"This app needs the Microsoft Edge WebView2 Runtime, which comes with Windows 11. "
    L"Install it from Microsoft, then try again.";

// Runs `f` on the UI thread: from a worker, or after the WebView2 event that asked for it returns.
void Defer(std::function<void()> f) {
  auto* p = new std::function<void()>(std::move(f));
  if (!PostMessageW(g_hwnd, WM_APP_RUN, 0, reinterpret_cast<LPARAM>(p))) delete p;
}

// Shows `msg` (a literal) and quits, once the WebView2 callback that found the problem has
// returned: a dialog opened inside one can hang.
void FailLater(const wchar_t* msg) {
  Defer([msg] {
    Fatal(msg);
    PostQuitMessage(1);
  });
}

std::wstring TakeStr(LPWSTR raw) {
  std::wstring s = raw ? raw : L"";
  CoTaskMemFree(raw);
  return s;
}

// Resizes the client area to cssW x cssH CSS pixels (0 keeps that side), within the monitor's
// work area. A maximized window is left alone.
void FitClient(int cssW, int cssH) {
  if (IsZoomed(g_hwnd)) return;
  const UINT dpi = GetDpiForWindow(g_hwnd);
  double scale = dpi / 96.0, zoom = 1.0;
  if (g_viewCtl) {
    ComPtr<ICoreWebView2Controller3> c3;
    if (SUCCEEDED(g_viewCtl.As(&c3))) c3->get_RasterizationScale(&scale);
    g_viewCtl->get_ZoomFactor(&zoom);
  }
  RECT cli;
  GetClientRect(g_hwnd, &cli);
  RECT want{0, 0, cssW > 0 ? (LONG)std::ceil(cssW * scale * zoom) : cli.right,
            cssH > 0 ? (LONG)std::ceil(cssH * scale * zoom) : cli.bottom};
  AdjustWindowRectExForDpi(&want, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
  RECT cur;
  GetWindowRect(g_hwnd, &cur);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
  const LONG w = std::min<LONG>(want.right - want.left, mi.rcWork.right - cur.left);
  const LONG h = std::min<LONG>(want.bottom - want.top, mi.rcWork.bottom - cur.top);
  SetWindowPos(g_hwnd, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// Right-click opens a menu only in text fields (to paste into Riot's login form).
HRESULT OnContextMenu(ICoreWebView2*, ICoreWebView2ContextMenuRequestedEventArgs* e) {
  ComPtr<ICoreWebView2ContextMenuTarget> target;
  BOOL editable = FALSE;
  if (SUCCEEDED(e->get_ContextMenuTarget(&target))) target->get_IsEditable(&editable);
  if (!editable) e->put_Handled(TRUE);
  return S_OK;
}

// Browser behavior off, on the store page and the sign-in pages alike: no DevTools, no browser
// shortcuts (F5, Ctrl+P, Ctrl+F...; editing keys still work), no zoom, swipe navigation or status
// bar, and the context menu only in text fields.
void LockDown(ICoreWebView2* wv) {
  ComPtr<ICoreWebView2Settings> s;
  if (SUCCEEDED(wv->get_Settings(&s))) {
    s->put_AreDevToolsEnabled(FALSE);
    s->put_IsStatusBarEnabled(FALSE);
    s->put_IsZoomControlEnabled(FALSE);
    ComPtr<ICoreWebView2Settings3> s3;
    if (SUCCEEDED(s.As(&s3))) s3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    ComPtr<ICoreWebView2Settings5> s5;
    if (SUCCEEDED(s.As(&s5))) s5->put_IsPinchZoomEnabled(FALSE);
    ComPtr<ICoreWebView2Settings6> s6;
    if (SUCCEEDED(s.As(&s6))) s6->put_IsSwipeNavigationEnabled(FALSE);
  }
  ComPtr<ICoreWebView2_11> v11;
  EventRegistrationToken t;
  if (SUCCEEDED(ComPtr<ICoreWebView2>(wv).As(&v11)))
    v11->add_ContextMenuRequested(Callback<ICoreWebView2ContextMenuRequestedEventHandler>(OnContextMenu).Get(), &t);
}

// Makes a hidden WebView filling the main window, in `profile` ("" = the default profile).
// `done` gets nullptr if that fails.
void CreateController(const std::wstring& profile, std::function<void(ICoreWebView2Controller*)> done) {
  auto handler = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
      [done](HRESULT hr, ICoreWebView2Controller* raw) -> HRESULT {
        if (FAILED(hr) || !raw) {
          done(nullptr);
          return S_OK;
        }
        ComPtr<ICoreWebView2Controller> c(raw);
        RECT rc;
        GetClientRect(g_hwnd, &rc);
        c->put_Bounds(rc);
        c->put_IsVisible(FALSE);
        ComPtr<ICoreWebView2Controller2> c2;  // kBg, so nothing white shows before the page
        if (SUCCEEDED(c.As(&c2))) c2->put_DefaultBackgroundColor({255, 14, 16, 20});
        ComPtr<ICoreWebView2Controller4> c4;  // a file dropped on a page would open in its place
        if (SUCCEEDED(c.As(&c4))) c4->put_AllowExternalDrop(FALSE);
        done(raw);
        return S_OK;
      });
  HRESULT hr;
  if (profile.empty()) {
    hr = g_env->CreateCoreWebView2Controller(g_hwnd, handler.Get());
  } else {
    ComPtr<ICoreWebView2ControllerOptions> opts;
    hr = g_env->CreateCoreWebView2ControllerOptions(&opts);
    if (SUCCEEDED(hr)) hr = opts->put_ProfileName(profile.c_str());
    if (SUCCEEDED(hr)) hr = g_env->CreateCoreWebView2ControllerWithOptions(g_hwnd, opts.Get(), handler.Get());
  }
  if (FAILED(hr)) handler->Invoke(hr, nullptr);
}

void CloseAuth(Account& a) {
  if (a.auth) a.auth->Close();
  a.auth = nullptr;
  a.awaiting = false;
}

// Erases a profile's data, Riot session included. Deleting removes its folder when the browser
// exits; if WebView2 refuses, clear the data instead.
void DeleteProfile(const std::wstring& profile) {
  CreateController(profile, [](ICoreWebView2Controller* raw) {
    if (!raw) return;
    ComPtr<ICoreWebView2Controller> c(raw);
    ComPtr<ICoreWebView2> wv;
    ComPtr<ICoreWebView2_13> wv13;
    ComPtr<ICoreWebView2Profile> p;
    ComPtr<ICoreWebView2Profile8> p8;
    ComPtr<ICoreWebView2Profile2> p2;
    c->get_CoreWebView2(&wv);
    if (wv && SUCCEEDED(wv.As(&wv13)) && SUCCEEDED(wv13->get_Profile(&p))) {
      if (SUCCEEDED(p.As(&p8)) && SUCCEEDED(p8->Delete())) return;  // closes this WebView too
      if (SUCCEEDED(p.As(&p2)) &&
          SUCCEEDED(p2->ClearBrowsingDataAll(Callback<ICoreWebView2ClearBrowsingDataCompletedHandler>(
                                                 [c](HRESULT) -> HRESULT {
                                                   c->Close();
                                                   return S_OK;
                                                 })
                                                 .Get())))
        return;
    }
    c->Close();
  });
}

void Render();

void ShowLogin(Account& a) {
  g_signingIn = &a;
  if (g_viewCtl) g_viewCtl->put_IsVisible(FALSE);
  FitClient(kLoginW, kLoginH);
  a.auth->put_IsVisible(TRUE);
  a.auth->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  SetWindowTextW(g_hwnd, (std::wstring(kAppName) + L" - Sign in (Esc to go back)").c_str());
}

void HideLogin() {
  if (g_signingIn && g_signingIn->auth) g_signingIn->auth->put_IsVisible(FALSE);
  g_signingIn = nullptr;
  SetWindowTextW(g_hwnd, kAppName);
  if (g_viewCtl) {
    g_viewCtl->put_IsVisible(TRUE);
    g_viewCtl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  }
  Render();
}

// Esc on the sign-in page. A listed account keeps its page loaded, hidden, for the next try;
// one being added is dropped with its profile.
void CancelLogin() {
  Account* a = g_signingIn;
  if (!a) return;
  if (!a->saved) {
    CloseAuth(*a);
    DeleteProfile(a->profile);
    Erase(a);
  }
  HideLogin();
}

void RemoveAccount(Account& a) {
  CloseAuth(a);
  DeleteProfile(a.profile);
  PruneRevealed(a.puuid, {});
  Erase(&a);
  SaveAccounts();
  Render();
}

void ApplyResult(const std::wstring& profile, Result r) {
  Account* a = Find(profile);
  if (!a || a->awaiting) return;  // removed, or a newer attempt is under way
  if (!r.error.empty()) {
    a->state = State::Failed;
    a->error = r.error;
  } else {
    for (const auto& b : g_accounts) {
      if (b.get() != a && b->saved && b->puuid == r.puuid) {  // signed in to one already listed
        RemoveAccount(*a);
        return;
      }
    }
    a->puuid = r.puuid;
    if (!r.name.empty()) {
      a->name = r.name;
      a->tag = r.tag;
    }
    a->items = std::move(r.items);
    a->night = std::move(r.night);
    a->nightEnd = r.nightEnd;
    PruneRevealed(a->puuid, a->night);
    a->state = State::Ready;
    SaveAccounts();
  }
  Render();
}

// Riot hands the tokens back in the redirect URL's fragment; take them from there (no cookie
// re-auth, so no Cloudflare TLS games). True when this URL was the redirect.
bool TakeTokens(Account& a, const std::wstring& url) {
  if (!a.awaiting) return false;
  core::Tokens t = core::TokensFrom(url, kRedirect);
  if (t.access.empty()) return false;
  a.awaiting = false;
  Defer([profile = a.profile, seq = a.authSeq, access = std::move(t.access), idToken = std::move(t.id)] {
    Account* acc = Live(profile, seq);
    if (!acc) return;
    CloseAuth(*acc);
    acc->saved = true;
    acc->state = State::Loading;
    SaveAccounts();
    if (g_signingIn == acc)
      HideLogin();
    else
      Render();
    std::thread([profile, access, idToken] {
      winrt::init_apartment();
      Result r;
      try {
        r = FetchStore(access, idToken);
      } catch (...) {
        r.error = L"Something went wrong.";
      }
      Defer([profile, r = std::move(r)]() mutable { ApplyResult(profile, std::move(r)); });
    }).detach();
  });
  return true;
}

void WatchAuth(ICoreWebView2Controller* c, ICoreWebView2* wv, const std::wstring& profile, unsigned seq) {
  EventRegistrationToken t;
  // Catch the redirect before the page loads and cancel it: playvalorant.com never has to render.
  wv->add_NavigationStarting(
      Callback<ICoreWebView2NavigationStartingEventHandler>(
          [profile, seq](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* e) -> HRESULT {
            LPWSTR raw = nullptr;
            e->get_Uri(&raw);
            const std::wstring uri = TakeStr(raw);
            Account* a = Live(profile, seq);
            if (a && TakeTokens(*a, uri)) e->put_Cancel(TRUE);
            return S_OK;
          })
          .Get(),
      &t);
  // Fallback in case a redirect only shows up as a source change.
  wv->add_SourceChanged(
      Callback<ICoreWebView2SourceChangedEventHandler>(
          [profile, seq](ICoreWebView2* w, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
            LPWSTR raw = nullptr;
            w->get_Source(&raw);
            const std::wstring uri = TakeStr(raw);
            if (Account* a = Live(profile, seq)) TakeTokens(*a, uri);
            return S_OK;
          })
          .Get(),
      &t);
  // A page that finishes loading without the redirect is Riot's login form: the session is gone.
  wv->add_NavigationCompleted(
      Callback<ICoreWebView2NavigationCompletedEventHandler>(
          [profile, seq](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* e) -> HRESULT {
            Account* a = Live(profile, seq);
            if (!a || !a->awaiting) return S_OK;
            BOOL ok = FALSE;
            e->get_IsSuccess(&ok);
            if (ok) a->loadedAt = GetTickCount64();
            if (a == g_signingIn) return S_OK;  // the user is on it
            if (ok) {
              a->state = State::SignedOut;
            } else {
              a->awaiting = false;
              a->state = State::Failed;
              a->error = L"Couldn't reach Riot. Check your connection.";
              Defer([profile, seq] {
                if (Account* acc = Live(profile, seq)) CloseAuth(*acc);
              });
            }
            Defer(Render);
            return S_OK;
          })
          .Get(),
      &t);
  // Esc leaves the sign-in page.
  c->add_AcceleratorKeyPressed(
      Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
          [profile, seq](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* e) -> HRESULT {
            COREWEBVIEW2_KEY_EVENT_KIND kind = COREWEBVIEW2_KEY_EVENT_KIND_KEY_UP;
            UINT key = 0;
            e->get_KeyEventKind(&kind);
            e->get_VirtualKey(&key);
            Account* a = Live(profile, seq);
            if (a && a == g_signingIn && key == VK_ESCAPE && kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN) {
              e->put_Handled(TRUE);
              Defer(CancelLogin);
            }
            return S_OK;
          })
          .Get(),
      &t);
}

// Opens Riot's authorize page in the account's profile. A live session redirects straight back
// with tokens; otherwise Riot shows its login form, kept hidden unless `show`.
void StartAuth(Account& acc, bool show) {
  CloseAuth(acc);
  const unsigned seq = ++acc.authSeq;
  acc.awaiting = true;
  if (!show) acc.state = State::Loading;
  if (show) g_loginOpening = true;
  CreateController(acc.profile, [profile = acc.profile, seq, show](ICoreWebView2Controller* raw) {
    if (show) g_loginOpening = false;
    Account* a = Live(profile, seq);
    ComPtr<ICoreWebView2Controller> c(raw);
    ComPtr<ICoreWebView2> wv;
    if (c) c->get_CoreWebView2(&wv);
    if (!a || !wv) {
      if (c) c->Close();
      if (a) {
        a->awaiting = false;
        if (a->saved) {
          a->state = State::Failed;
          a->error = L"Couldn't open Riot's sign-in page.";
        } else {
          Erase(a);
        }
        Render();
      }
      return;
    }
    a->auth = c;
    LockDown(wv.Get());
    WatchAuth(c.Get(), wv.Get(), profile, seq);
    if (show) ShowLogin(*a);
    wv->Navigate(kAuthorizeUrl);
  });
}

void SignIn(Account& a) {
  if (g_signingIn || g_loginOpening) return;
  if (!a.auth || !a.awaiting) {
    StartAuth(a, true);
    return;
  }
  if (GetTickCount64() - a.loadedAt > 10 * 60 * 1000) {  // an old login form may refuse to submit
    ComPtr<ICoreWebView2> wv;
    a.auth->get_CoreWebView2(&wv);
    if (wv) wv->Navigate(kAuthorizeUrl);
  }
  ShowLogin(a);
}

void AddAccount() {
  if (g_signingIn || g_loginOpening) return;
  g_accounts.push_back(std::make_unique<Account>());
  g_accounts.back()->profile = NewProfileName();
  StartAuth(*g_accounts.back(), true);
}

// ---------- the store page (src/ui.html; messages in docs/PLAN.md, App shell) ----------
void Post(const std::wstring& json) {  if (g_view) g_view->PostWebMessageAsJson(json.c_str());
}

// What the store page shows: every listed account with its state, daily store and night market.
// `seq` tags the page's height report.
std::wstring StoreJson(const std::vector<Account*>& shown, unsigned seq) {
  static const wchar_t* const kStates[] = {L"loading", L"ready", L"signedout", L"failed"};  // as State
  const std::time_t now = std::time(nullptr);
  std::wstring j = L"{\"type\":\"accounts\",\"seq\":" + std::to_wstring(seq) + L",\"accounts\":[";
  for (size_t i = 0; i < shown.size(); ++i) {
    const Account& a = *shown[i];
    j += std::wstring(i ? L"," : L"") + L"{\"profile\":" + core::JsonStr(a.profile) + L",\"name\":" +
         core::JsonStr(a.name) + L",\"tag\":" + core::JsonStr(a.tag) + L",\"state\":\"" + kStates[(int)a.state] +
         L"\",\"error\":" + core::JsonStr(a.error) + L",\"items\":[";
    for (size_t k = 0; k < a.items.size(); ++k) j += (k ? L"," : L"") + core::ItemJson(a.items[k]);
    j += L"],\"night\":";
    if (!a.night.empty() && a.nightEnd > now) {
      j += L"{\"left\":" + std::to_wstring(a.nightEnd - now) + L",\"cards\":[";
      for (size_t k = 0; k < a.night.size(); ++k)
        j += (k ? L"," : L"") + core::NightJson(a.night[k], Revealed(a, a.night[k]));
      j += L"]}";
    } else {
      j += L"null";
    }
    j += L"}";
  }
  return j + L"]}";
}

void ShowLoading() {
  if (g_showingLoading) return;
  g_showingLoading = true;
  ++g_pageSeq;  // a late height report from what it replaces no longer counts
  FitClient(kLoadW, kLoadH);
  Post(L"{\"type\":\"loading\"}");
}

// Brings the store page up to date with the accounts. Waits while a sign-in page is on screen.
void Render() {
  if (!g_pageReady || g_signingIn) return;
  std::vector<Account*> shown;
  bool anyLoading = false, allLoading = true, allSignedOut = true;
  for (const auto& a : g_accounts) {
    if (!a->saved) continue;
    shown.push_back(a.get());
    if (a->state == State::Loading) anyLoading = true;
    if (a->state != State::Loading) allLoading = false;
    if (a->state != State::SignedOut) allSignedOut = false;
  }
  if (!g_settled) {  // first round: one loading screen until every account has an answer
    if (anyLoading) {
      ShowLoading();
      return;
    }
    g_settled = true;
    if (shown.empty()) {
      AddAccount();
      return;
    }
    if (allSignedOut) {
      SignIn(*shown.front());
      return;
    }
  }
  if (!shown.empty() && allLoading) {
    ShowLoading();
    return;
  }
  FitClient(kPageW, 0);
  g_showingLoading = false;
  Post(StoreJson(shown, ++g_pageSeq));
}

// A message from the store page: a verb, then its fields.
void Handle(const std::vector<std::wstring>& f) {
  const std::wstring& verb = f[0];
  const std::wstring arg = f.size() > 1 ? f[1] : L"";  if (verb == L"ready") {
    g_pageReady = true;
    Render();
  } else if (verb == L"height") {
    if (!g_signingIn && f.size() > 2 && arg == std::to_wstring(g_pageSeq)) FitClient(0, _wtoi(f[2].c_str()));
  } else if (verb == L"add") {
    AddAccount();
  } else if (verb == L"reveal") {  // the page has already turned the card: just remember it
    for (const auto& a : g_accounts) {
      for (const NightOffer& n : a->night) {
        if (n.id == arg && !a->puuid.empty()) {
          g_revealed.insert(a->puuid + L"\t" + arg);
          SaveRevealed();
          return;
        }
      }
    }
  } else if (verb == L"signin" || verb == L"retry" || verb == L"remove") {
    Account* a = Find(arg);
    if (!a || !a->saved || g_signingIn) return;
    if (verb == L"signin") {
      SignIn(*a);
    } else if (verb == L"retry") {
      StartAuth(*a, false);
      Render();
    } else {
      RemoveAccount(*a);
    }
  }
}

// Only the store page has this handler; the sign-in pages can't talk to the app.
HRESULT OnPageMessage(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* e) {
  LPWSTR raw = nullptr;
  if (FAILED(e->TryGetWebMessageAsString(&raw))) return S_OK;
  Defer([f = core::Split(TakeStr(raw), L'\n')] { Handle(f); });
  return S_OK;
}

std::wstring LoadUi() {
  HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kUiResource), RT_RCDATA);
  HGLOBAL mem = res ? LoadResource(nullptr, res) : nullptr;
  const char* p = mem ? static_cast<const char*>(LockResource(mem)) : nullptr;
  if (!p) return {};
  std::string page(p, SizeofResource(nullptr, res));
  if (page.starts_with("\xEF\xBB\xBF")) page.erase(0, 3);
  return core::Wide(page);
}

// Shows the page, which opens on its loading screen and says "ready" when it takes messages.
void LoadPage() {
  if (!g_view) return;
  g_pageLoaded = g_pageReady = false;
  g_showingLoading = true;
  g_view->NavigateToString(LoadUi().c_str());
}

void OnStoreView(ICoreWebView2Controller* c) {
  if (c) c->get_CoreWebView2(&g_view);
  if (!g_view) {
    FailLater(L"WebView2 failed to start.");
    return;
  }
  g_viewCtl = c;
  g_viewCtl->put_IsVisible(TRUE);
  LockDown(g_view.Get());
  EventRegistrationToken t;
  g_view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(OnPageMessage).Get(), &t);
  // Once the page is up nothing may replace it.
  g_view->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                                     [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* e) {
                                       if (g_pageLoaded) e->put_Cancel(TRUE);
                                       return S_OK;
                                     }).Get(),
                                 &t);
  g_view->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                      [](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) {
                                        g_pageLoaded = true;
                                        return S_OK;
                                      }).Get(),
                                  &t);
  g_view->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                                     [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* e) {
                                       e->put_Handled(TRUE);
                                       return S_OK;
                                     }).Get(),
                                 &t);
  // If the page's process dies, load it again; the accounts are all here.
  g_view->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
                                [](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* e) {
                                  COREWEBVIEW2_PROCESS_FAILED_KIND kind;
                                  if (SUCCEEDED(e->get_ProcessFailedKind(&kind)) &&
                                      kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED)
                                    Defer(LoadPage);
                                  return S_OK;
                                }).Get(),
                            &t);
  LoadPage();
}

HRESULT OnEnvironment(HRESULT hr, ICoreWebView2Environment* env) {
  if (SUCCEEDED(hr) && env) ComPtr<ICoreWebView2Environment>(env).As(&g_env);
  if (!g_env) {  // missing, or too old for profiles
    FailLater(kNeedRuntime);
    return S_OK;
  }
  for (const auto& a : g_accounts) StartAuth(*a, false);
  CreateController(kViewProfile, OnStoreView);
  return S_OK;
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_SIZE: {
      RECT rc;
      GetClientRect(h, &rc);
      if (g_viewCtl) g_viewCtl->put_Bounds(rc);
      for (const auto& a : g_accounts)
        if (a->auth) a->auth->put_Bounds(rc);
      return 0;
    }
    case WM_DPICHANGED: {
      const RECT* r = reinterpret_cast<const RECT*>(l);
      SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_APP_RUN: {
      std::unique_ptr<std::function<void()>> f(reinterpret_cast<std::function<void()>*>(l));
      (*f)();
      return 0;
    }
    case WM_DESTROY:
      for (const auto& a : g_accounts) CloseAuth(*a);
      if (g_viewCtl) g_viewCtl->Close();
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
  if (InTempDir()) {
    Fatal(L"Unzip the ValorantStore folder first, then run valorant-store.exe from there. "
          L"Run from inside the zip, the app can't keep your logins.");
    return 1;
  }
  if (!PrepareDataDir()) {
    Fatal((L"The app can't save its data in " + DataDir() +
           L". Move the ValorantStore folder somewhere you can write to, such as Documents.")
              .c_str());
    return 1;
  }
  LoadAccounts();
  LoadRevealed();

  WNDCLASSEXW wc{sizeof wc};
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));  // res/app.rc
  wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                 GetSystemMetrics(SM_CYSMICON), 0);
  wc.hbrBackground = CreateSolidBrush(kBg);
  wc.lpszClassName = L"ValorantStore";
  RegisterClassExW(&wc);

  const UINT dpi = GetDpiForSystem();
  RECT r{0, 0, MulDiv(kLoadW, dpi, 96), MulDiv(kLoadH, dpi, 96)};  // it opens on the loading screen
  AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
  g_hwnd = CreateWindowExW(0, wc.lpszClassName, kAppName, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
  if (!g_hwnd) return 1;
  BOOL dark = TRUE;
  DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
  ShowWindow(g_hwnd, show);
  UpdateWindow(g_hwnd);

  HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, DataDir().c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(OnEnvironment).Get());
  if (FAILED(hr)) {
    Fatal(kNeedRuntime);
    return 1;
  }

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return (int)msg.wParam;
}
