// valorant-store: log in on Riot's own login page (WebView2), then show today's daily store.
// Runs locally against the player's own account; tokens never leave this process except to Riot.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <winhttp.h>
#include <wrl.h>
#undef GetObject  // windows.h macro would rename JsonValue::GetObject

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.System.UserProfile.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "WebView2.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValueType;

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
constexpr wchar_t kVpUuid[] = L"85ad13f7-3d1b-5128-9eb2-7cde8abe3cf8";
constexpr wchar_t kFallbackVersion[] = L"release-10.00-shipping-0-0000000";
constexpr wchar_t kAppName[] = L"Valorant Daily Store";
constexpr UINT WM_APP_SHOW = WM_APP + 1;
constexpr COLORREF kBg = RGB(14, 16, 20);

HWND g_hwnd = nullptr;
ComPtr<ICoreWebView2Controller> g_controller;
ComPtr<ICoreWebView2> g_webview;
bool g_started = false;
bool g_fitPending = false;  // the page being shown will report its height; fit the window to it

// What the worker hands back to the UI thread.
struct View {
  std::wstring html;
  bool fit = false;
};

// ---------- strings ----------
std::wstring Wide(std::string_view s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

std::string Utf8(std::wstring_view w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring Esc(const std::wstring& s) {
  std::wstring o;
  for (wchar_t c : s) {
    switch (c) {
      case L'&': o += L"&amp;"; break;
      case L'<': o += L"&lt;"; break;
      case L'>': o += L"&gt;"; break;
      case L'"': o += L"&quot;"; break;
      case L'\'': o += L"&#39;"; break;
      default: o += c;
    }
  }
  return o;
}

std::wstring Commas(long long n) {
  std::wstring s = std::to_wstring(n);
  for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert(i, L",");
  return s;
}

// Value of `key` in an a=1&b=2 query/fragment string.
std::wstring Param(const std::wstring& q, const wchar_t* key) {
  const std::wstring k = std::wstring(key) + L"=";
  for (size_t pos = 0; pos < q.size();) {
    size_t end = q.find(L'&', pos);
    if (end == std::wstring::npos) end = q.size();
    if (q.compare(pos, k.size(), k) == 0) return q.substr(pos + k.size(), end - pos - k.size());
    pos = end + 1;
  }
  return {};
}

std::string B64UrlDecode(std::string_view in) {
  static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  int val = 0, bits = -8;
  for (char ch : in) {
    const char* p = ch ? std::strchr(kTable, ch) : nullptr;
    if (!p) break;  // '=' padding or junk ends the data
    val = (val << 6) + int(p - kTable);
    bits += 6;
    if (bits >= 0) {
      out.push_back(char((val >> bits) & 0xFF));
      bits -= 8;
    }
  }
  return out;
}

// ---------- JSON (Windows.Data.Json; null/empty on any shape mismatch) ----------
JsonObject Parse(const std::string& body) {
  JsonObject o{nullptr};
  if (!body.empty() && !JsonObject::TryParse(winrt::to_hstring(body), o)) o = nullptr;
  return o;
}

JsonArray ParseArr(const std::string& body) {
  JsonArray a{nullptr};
  if (!body.empty() && !JsonArray::TryParse(winrt::to_hstring(body), a)) a = nullptr;
  return a;
}

JsonObject Obj(const JsonObject& o, const wchar_t* k) {
  if (!o || !o.HasKey(k)) return nullptr;
  auto v = o.Lookup(k);
  return v.ValueType() == JsonValueType::Object ? v.GetObject() : nullptr;
}

JsonArray Arr(const JsonObject& o, const wchar_t* k) {
  if (!o || !o.HasKey(k)) return nullptr;
  auto v = o.Lookup(k);
  return v.ValueType() == JsonValueType::Array ? v.GetArray() : nullptr;
}

std::wstring Str(const JsonObject& o, const wchar_t* k) {
  if (!o || !o.HasKey(k)) return {};
  auto v = o.Lookup(k);
  return v.ValueType() == JsonValueType::String ? std::wstring(v.GetString()) : std::wstring{};
}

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

// ---------- pages ----------
std::wstring Page(const std::wstring& body, const wchar_t* accent = L"#ff4655") {
  return LR"HTML(<!doctype html><html lang="zh-Hant"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>Valorant</title>
<style>
  :root { color-scheme: dark; }
  * { box-sizing: border-box; }
  body { margin: 0; padding: 20px; background: #0e1014; color: #dfe3ea;
         font: 15px/1.5 "Segoe UI", "Microsoft JhengHei", system-ui, sans-serif; }
  h1 { font-size: 22px; margin: 12px 4px 14px; color: )HTML" +
         std::wstring(accent) + LR"HTML(; }
  p { margin: 0 4px 12px; color: #c3c9d4; }
  .grid { display: grid; grid-template-columns: 1fr 1fr; gap: 14px; }
  .card { background: #1e2128; border: 1px solid #2c3038; border-radius: 12px;
          padding: 14px; display: flex; flex-direction: column; }
  .card img, .noimg { width: 100%; height: 96px; object-fit: contain; }
  .name { margin-top: 10px; font-size: 14px; font-weight: 600; }
  .vp { margin-top: 4px; color: #c9b177; font-size: 13px; }
  .who { margin: 0 4px 14px; font-size: 18px; font-weight: 600; color: #e8e8e8; }
  .tag { margin-left: 4px; color: #8a909b; font-weight: 400; }
  .center { position: fixed; inset: 0; display: flex; align-items: center; justify-content: center;
            font-size: 20px; font-weight: 600; color: #e8e8e8;
            padding-left: 1.2em; }  /* mirrors .dots so the word itself sits dead center */
  .dots { display: inline-block; width: 1.2em; }  /* fixed width: the text doesn't shift as dots grow */
</style></head><body>)HTML" +
         body + L"</body></html>";
}

std::wstring LoadingPage() {
  return Page(
      L"<div class=\"center\">Loading<span class=\"dots\" id=\"d\">.</span></div>"
      L"<script>let n=1;setInterval(()=>{n=n%3+1;"
      L"document.getElementById('d').textContent='.'.repeat(n)},400)</script>");
}

std::wstring FailPage(const std::wstring& msg) {
  return Page(L"<h1>出了點問題</h1><p>" + Esc(msg) + L"</p><p>關掉這個視窗重開再試一次。</p>",
              L"#c08079");
}

struct Item {
  std::wstring uuid, name, icon;
  long long vp = -1;
};

// `name`/`tag` make up the Riot ID shown above the cards; empty name leaves the header out.
std::wstring StorePage(const std::vector<Item>& items, const std::wstring& name, const std::wstring& tag) {
  std::wstring who;
  if (!name.empty())
    who = L"<div class=\"who\">" + Esc(name) +
          (tag.empty() ? L"" : L"<span class=\"tag\">#" + Esc(tag) + L"</span>") + L"</div>";
  std::wstring cards;
  for (const auto& it : items) {
    cards += L"<div class=\"card\">";
    cards += it.icon.empty() ? L"<div class=\"noimg\"></div>"
                             : L"<img src=\"" + Esc(it.icon) + L"\" alt=\"\">";
    cards += L"<div class=\"name\">" + Esc(it.name) + L"</div>";
    cards += L"<div class=\"vp\">" + (it.vp >= 0 ? Commas(it.vp) + L" VP" : L"") + L"</div></div>";
  }
  // Card images have a fixed CSS height, so the layout is final here: report it for FitHeight.
  return Page(who + L"<div class=\"grid\">" + cards + L"</div>"
              L"<script>chrome.webview.postMessage("
              L"String(Math.ceil(document.body.getBoundingClientRect().height)))</script>");
}

// ---------- store ----------
// VP price from a Cost dict: the known VP id if present, else its single currency
// (Riot's live VP id has differed from the documented one).
long long Vp(const JsonObject& cost) {
  if (!cost || cost.Size() == 0) return -1;
  auto num = [](const auto& v) { return v.ValueType() == JsonValueType::Number ? (long long)v.GetNumber() : -1LL; };
  if (cost.HasKey(kVpUuid)) return num(cost.Lookup(kVpUuid));
  if (cost.Size() == 1) return num(cost.First().Current().Value());
  return -1;
}

// valorant-api.com language for skin names, from the top of the user's preferred languages in
// Windows Settings (not the display language: that can be English with Chinese preferred).
// valorant-api.com serves only these; anything else gets English. Call on a WinRT-initialized thread.
std::wstring SkinLanguage() {
  std::wstring loc;  // BCP-47, e.g. zh-Hant-TW
  try {
    auto langs = winrt::Windows::System::UserProfile::GlobalizationPreferences::Languages();
    if (langs.Size() > 0) loc = langs.GetAt(0);
  } catch (...) {
  }
  const std::wstring lang = loc.substr(0, loc.find(L'-'));
  if (lang == L"zh")
    return loc == L"zh-CN" || loc == L"zh-SG" || loc.find(L"Hans") != std::wstring::npos ? L"zh-CN" : L"zh-TW";
  if (lang == L"es") return loc == L"es-ES" ? L"es-ES" : L"es-MX";
  for (const wchar_t* s : {L"ar-AE", L"de-DE", L"fr-FR", L"id-ID", L"it-IT", L"ja-JP", L"ko-KR",
                           L"pl-PL", L"pt-BR", L"ru-RU", L"th-TH", L"tr-TR", L"vi-VN"})
    if (lang == std::wstring(s, 2)) return s;
  return L"en-US";
}

View FetchStore(const std::wstring& access, const std::wstring& idToken) {
  const std::wstring relogin = L"登入資料讀不到，請重新登入一次。";
  size_t d1 = access.find(L'.'), d2 = access.find(L'.', d1 + 1);
  if (d1 == std::wstring::npos || d2 == std::wstring::npos) return {FailPage(relogin)};
  const std::wstring puuid = Str(Parse(B64UrlDecode(Utf8(access.substr(d1 + 1, d2 - d1 - 1)))), L"sub");
  if (puuid.empty()) return {FailPage(relogin)};

  Http http;
  const std::wstring auth = L"Authorization: Bearer " + access + L"\r\nContent-Type: application/json\r\n";
  // The three token-side calls don't depend on each other: run them at once.
  auto entF = std::async(std::launch::async, [&] {
    return http.Send(L"POST", L"entitlements.auth.riotgames.com", L"/api/token/v1", auth, "{}");
  });
  auto geoF = std::async(std::launch::async, [&] {
    return http.Send(L"PUT", L"riot-geo.pas.si.riotgames.com", L"/pas/v1/product/valorant", auth,
                     "{\"id_token\":\"" + Utf8(idToken) + "\"}");
  });
  auto verF = std::async(std::launch::async,
                         [&] { return http.Send(L"GET", L"valorant-api.com", L"/v1/version"); });
  const std::wstring ent = Str(Parse(entF.get().body), L"entitlements_token");
  std::wstring region = Str(Obj(Parse(geoF.get().body), L"affinities"), L"live");
  std::wstring ver = Str(Obj(Parse(verF.get().body), L"data"), L"riotClientVersion");
  if (ent.empty()) return {FailPage(relogin)};
  if (region.empty()) region = L"ap";
  if (ver.empty()) ver = kFallbackVersion;
  const std::wstring shard = (region == L"latam" || region == L"br") ? L"na" : region;

  const std::wstring pd = auth + L"X-Riot-Entitlements-JWT: " + ent +
                          L"\r\nX-Riot-ClientPlatform: " + kClientPlatform +
                          L"\r\nX-Riot-ClientVersion: " + ver + L"\r\n";
  const std::wstring pdHost = L"pd." + shard + L".a.pvp.net";
  // Riot ID for the page header, alongside the store call.
  auto nameF = std::async(std::launch::async, [&] {
    return http.Send(L"PUT", pdHost, L"/name-service/v2/players", pd, "[\"" + Utf8(puuid) + "\"]");
  });
  Resp store = http.Send(L"POST", pdHost, L"/store/v3/storefront/" + puuid, pd, "{}");
  JsonArray offers = Arr(Obj(Parse(store.body), L"SkinsPanelLayout"), L"SingleItemStoreOffers");
  if (store.status != 200 || !offers) return {FailPage(L"商店暫時查不到，請稍後再試。")};

  std::vector<Item> items;
  for (const auto& v : offers) {
    if (v.ValueType() != JsonValueType::Object) continue;
    JsonObject o = v.GetObject();
    Item it;
    JsonArray rewards = Arr(o, L"Rewards");
    if (rewards && rewards.Size() > 0 && rewards.GetAt(0).ValueType() == JsonValueType::Object)
      it.uuid = Str(rewards.GetAt(0).GetObject(), L"ItemID");
    if (it.uuid.empty()) it.uuid = Str(o, L"OfferID");
    it.vp = Vp(Obj(o, L"Cost"));
    items.push_back(std::move(it));
  }

  // One small lookup per skin, all at once, instead of the full multi-MB skin list.
  const std::wstring lang = SkinLanguage();
  std::vector<std::future<Resp>> skins;
  for (const auto& it : items) {
    skins.push_back(std::async(std::launch::async, [&http, &lang, id = it.uuid] {
      return http.Send(L"GET", L"valorant-api.com", L"/v1/weapons/skinlevels/" + id + L"?language=" + lang);
    }));
  }
  for (size_t i = 0; i < items.size(); ++i) {
    JsonObject data = Obj(Parse(skins[i].get().body), L"data");
    items[i].name = Str(data, L"displayName");
    items[i].icon = Str(data, L"displayIcon");
    if (items[i].name.empty()) items[i].name = L"未知造型";
  }

  std::wstring gameName, tag;
  JsonArray names = ParseArr(nameF.get().body);
  if (names && names.Size() > 0 && names.GetAt(0).ValueType() == JsonValueType::Object) {
    JsonObject me = names.GetAt(0).GetObject();
    gameName = Str(me, L"GameName");
    tag = Str(me, L"TagLine");
  }
  return {StorePage(items, gameName, tag), true};
}

// ---------- UI ----------
void Fatal(const wchar_t* msg) { MessageBoxW(g_hwnd, msg, kAppName, MB_ICONERROR); }

void PostShow(View v) {
  auto* p = new View(std::move(v));
  if (!PostMessageW(g_hwnd, WM_APP_SHOW, 0, reinterpret_cast<LPARAM>(p))) delete p;
}

// Resize the window so its client area is exactly `cssPx` CSS pixels tall (keeps width and top).
void FitHeight(int cssPx) {
  if (cssPx <= 0 || !g_controller || IsZoomed(g_hwnd)) return;
  const UINT dpi = GetDpiForWindow(g_hwnd);
  double scale = dpi / 96.0, zoom = 1.0;
  ComPtr<ICoreWebView2Controller3> c3;
  if (SUCCEEDED(g_controller.As(&c3))) c3->get_RasterizationScale(&scale);
  g_controller->get_ZoomFactor(&zoom);
  RECT want{0, 0, 0, (LONG)std::ceil(cssPx * scale * zoom)};
  AdjustWindowRectExForDpi(&want, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
  RECT cur;
  GetWindowRect(g_hwnd, &cur);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
  const LONG h = std::min<LONG>(want.bottom - want.top, mi.rcWork.bottom - cur.top);
  SetWindowPos(g_hwnd, nullptr, 0, 0, cur.right - cur.left, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// Riot hands the tokens back in the redirect URL's fragment; take them from there (no cookie
// re-auth, so no Cloudflare TLS games). True when this URL was the redirect and the fetch started.
bool TryStart(const std::wstring& url) {
  if (g_started || url.rfind(kRedirect, 0) != 0) return false;
  size_t cut = url.find(L'#');
  if (cut == std::wstring::npos) cut = url.find(L'?');
  if (cut == std::wstring::npos) return false;
  const std::wstring frag = url.substr(cut + 1);
  std::wstring access = Param(frag, L"access_token"), idToken = Param(frag, L"id_token");
  if (access.empty()) return false;
  g_started = true;
  PostShow({LoadingPage()});
  std::thread([access = std::move(access), idToken = std::move(idToken)] {
    winrt::init_apartment();
    View v;
    try {
      v = FetchStore(access, idToken);
    } catch (...) {
      v = {FailPage(L"發生錯誤。")};
    }
    PostShow(std::move(v));
  }).detach();
  return true;
}

std::wstring UriOf(LPWSTR raw) {
  std::wstring u = raw ? raw : L"";
  CoTaskMemFree(raw);
  return u;
}

HRESULT OnController(HRESULT hr, ICoreWebView2Controller* ctl) {
  if (FAILED(hr) || !ctl) {
    Fatal(L"WebView2 啟動失敗。");
    return hr;
  }
  g_controller = ctl;
  g_controller->get_CoreWebView2(&g_webview);
  ComPtr<ICoreWebView2Controller2> c2;
  if (SUCCEEDED(g_controller.As(&c2))) c2->put_DefaultBackgroundColor({255, 14, 16, 20});
  RECT rc;
  GetClientRect(g_hwnd, &rc);
  g_controller->put_Bounds(rc);

  EventRegistrationToken t;
  // Catch the redirect before the page loads and cancel it: playvalorant.com never has to render.
  g_webview->add_NavigationStarting(
      Callback<ICoreWebView2NavigationStartingEventHandler>(
          [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a) -> HRESULT {
            LPWSTR raw = nullptr;
            a->get_Uri(&raw);
            if (TryStart(UriOf(raw))) a->put_Cancel(TRUE);
            return S_OK;
          })
          .Get(),
      &t);
  // Fallback in case a redirect only shows up as a source change.
  g_webview->add_SourceChanged(
      Callback<ICoreWebView2SourceChangedEventHandler>(
          [](ICoreWebView2* wv, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
            LPWSTR raw = nullptr;
            wv->get_Source(&raw);
            TryStart(UriOf(raw));
            return S_OK;
          })
          .Get(),
      &t);
  // The store page posts its content height once; only that page is trusted to resize us.
  g_webview->add_WebMessageReceived(
      Callback<ICoreWebView2WebMessageReceivedEventHandler>(
          [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* a) -> HRESULT {
            LPWSTR raw = nullptr;
            if (g_fitPending && SUCCEEDED(a->TryGetWebMessageAsString(&raw)) && raw) {
              g_fitPending = false;
              FitHeight(_wtoi(raw));
            }
            CoTaskMemFree(raw);
            return S_OK;
          })
          .Get(),
      &t);
  g_webview->Navigate(kAuthorizeUrl);
  return S_OK;
}

HRESULT OnEnvironment(HRESULT hr, ICoreWebView2Environment* env) {
  if (FAILED(hr) || !env) {
    Fatal(L"需要 Microsoft Edge WebView2 Runtime（Windows 11 內建）。");
    PostQuitMessage(1);
    return hr;
  }
  return env->CreateCoreWebView2Controller(
      g_hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(OnController).Get());
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_SIZE:
      if (g_controller) {
        RECT rc;
        GetClientRect(h, &rc);
        g_controller->put_Bounds(rc);
      }
      return 0;
    case WM_DPICHANGED: {
      const RECT* r = reinterpret_cast<const RECT*>(l);
      SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_APP_SHOW: {
      std::unique_ptr<View> v(reinterpret_cast<View*>(l));
      g_fitPending = v->fit;
      if (g_webview) g_webview->NavigateToString(v->html.c_str());
      return 0;
    }
    case WM_DESTROY:
      if (g_controller) g_controller->Close();
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

std::wstring DataDir() {
  PWSTR base = nullptr;
  std::wstring dir;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) dir = base;
  CoTaskMemFree(base);
  return dir + L"\\ValorantStore";  // login session lives here so a re-run can skip the password
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;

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
  g_hwnd = CreateWindowExW(0, wc.lpszClassName, kAppName, WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(560, dpi, 96), MulDiv(860, dpi, 96),
                           nullptr, nullptr, inst, nullptr);
  if (!g_hwnd) return 1;
  BOOL dark = TRUE;
  DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
  ShowWindow(g_hwnd, show);
  UpdateWindow(g_hwnd);

  HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, DataDir().c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(OnEnvironment).Get());
  if (FAILED(hr)) {
    Fatal(L"需要 Microsoft Edge WebView2 Runtime（Windows 11 內建）。");
    return 1;
  }

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return (int)msg.wParam;
}
