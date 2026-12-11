// valorant-store: show today's VALORANT daily store, and the night market when one is on, for one
// or more Riot accounts. Each account signs in on Riot's own login page in its own WebView2
// profile, so its session survives restarts.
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
#include <cstring>
#include <ctime>
#include <cwchar>
#include <cwctype>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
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
constexpr wchar_t kViewProfile[] = L"view";  // the store page's own profile; never signs in
constexpr UINT WM_APP_RUN = WM_APP + 1;
constexpr COLORREF kBg = RGB(14, 16, 20);
// Client sizes in CSS pixels: the loading screen, the sign-in page, and the store page's width
// (four cards a row).
constexpr int kLoadW = 460, kLoadH = 400, kLoginW = 544, kLoginH = 800, kPageW = 920;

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

double Num(const JsonObject& o, const wchar_t* k, double fallback = 0) {
  if (!o || !o.HasKey(k)) return fallback;
  auto v = o.Lookup(k);
  return v.ValueType() == JsonValueType::Number ? v.GetNumber() : fallback;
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

using Rows = std::vector<std::vector<std::wstring>>;

// A UTF-8 text file in the data folder as rows of tab-separated fields, blank lines skipped;
// empty if it's missing. (Win32 file calls rather than iostreams, which would add ~100 KB to the exe.)
Rows ReadRows(const wchar_t* name) {
  Rows rows;
  HANDLE f = CreateFileW((DataDir() + L"\\" + name).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return rows;
  std::string text;
  char buf[4096];
  for (DWORD got = 0; ReadFile(f, buf, sizeof buf, &got, nullptr) && got > 0;) text.append(buf, got);
  CloseHandle(f);
  const std::wstring w = Wide(text);
  for (size_t at = 0; at < w.size();) {
    size_t nl = w.find(L'\n', at);
    if (nl == std::wstring::npos) nl = w.size();
    std::wstring line = w.substr(at, nl - at);
    at = nl + 1;
    if (!line.empty() && line.back() == L'\r') line.pop_back();
    if (line.empty()) continue;
    auto& row = rows.emplace_back();
    for (size_t pos = 0;;) {
      const size_t end = line.find(L'\t', pos);
      row.push_back(line.substr(pos, end - pos));
      if (end == std::wstring::npos) break;
      pos = end + 1;
    }
  }
  return rows;
}

void WriteRows(const wchar_t* name, const Rows& rows) {
  std::wstring text;
  for (const auto& row : rows) {
    for (size_t i = 0; i < row.size(); ++i) text += (i ? L"\t" : L"") + row[i];
    text += L'\n';
  }
  const std::string out = Utf8(text);
  CreateDirectoryW(DataDir().c_str(), nullptr);
  HANDLE f = CreateFileW((DataDir() + L"\\" + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  DWORD wrote = 0;
  WriteFile(f, out.data(), (DWORD)out.size(), &wrote, nullptr);
  CloseHandle(f);
}

// ---------- pages ----------
// A full page around `body`.
std::wstring Page(const std::wstring& body) {
  return LR"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>Valorant</title>
<style>
  :root { color-scheme: dark; }
  * { box-sizing: border-box; }
  body { margin: 0; padding: 20px; background: #0e1014; color: #dfe3ea;
         font: 15px/1.5 "Segoe UI", "Microsoft JhengHei", system-ui, sans-serif; }
  p { margin: 0 4px 12px; color: #c3c9d4; }
  .grid { display: grid; grid-template-columns: repeat(4, 1fr); gap: 14px; }
  .card { background: #1e2128; border: 1px solid #2c3038; border-radius: 12px;
          padding: 14px; display: flex; flex-direction: column; }
  .card img, .noimg { width: 100%; height: 96px; object-fit: contain; }
  .name { margin-top: 10px; font-size: 14px; font-weight: 600; }
  /* price row at the card's bottom, level across a row however the names wrap; rarity dot on its right */
  .bottom { margin-top: auto; padding-top: 6px; display: flex; align-items: center; justify-content: space-between; }
  .vp { color: #c9b177; font-size: 13px; }
  .dot { width: 10px; height: 10px; border-radius: 50%; flex: none; }
  section + section { margin-top: 24px; }
  /* night market: six cards a row, each face down until clicked */
  .nm { margin-top: 18px; }
  .nm-head { display: flex; align-items: baseline; justify-content: space-between; margin: 0 4px 10px; }
  .nm-title { font-size: 13px; font-weight: 700; letter-spacing: .08em; color: #e8e8e8; }
  .nm-ends { font-size: 12px; color: #8a909b; }
  .nm .grid { grid-template-columns: repeat(6, 1fr); }
  .nm .card { padding: 12px; }
  .nm .card img, .nm .noimg { height: 80px; }
  .nm .name { font-size: 13px; }
  .was { margin-top: auto; padding-top: 6px; display: flex; align-items: center; gap: 6px;
         font-size: 12px; line-height: 1.3; }
  .was s { color: #6b717c; }
  .off { font-size: 11px; font-weight: 600; color: #9aa0aa; background: #2a2e36; border-radius: 4px; padding: 0 5px; }
  .was + .bottom { margin-top: 2px; padding-top: 0; }
  /* both faces share one grid cell, so it's as tall as the face-up card: turning one never moves the layout */
  .flip { display: grid; perspective: 900px; cursor: pointer; }
  .flip.open { cursor: default; }
  .face { grid-area: 1 / 1; backface-visibility: hidden; transition: transform .55s ease; }
  .front { transform: rotateY(180deg); }
  .open .front { transform: none; }
  .open .back { transform: rotateY(-180deg); }
  /* face down: nothing about the skin, except its rarity's color on hover */
  .back { display: flex; align-items: center; justify-content: center; border-radius: 12px;
          background: #181b21; border: 1px solid #2c3038; color: #50555f;
          font-size: 11px; font-weight: 700; letter-spacing: .18em;
          transition: transform .55s ease, border-color .15s, color .15s; }
  .flip:not(.open):hover .back { border-color: var(--tier, #8a909b); color: var(--tier, #8a909b); }
  .head { display: flex; align-items: baseline; justify-content: space-between; margin: 0 4px 12px; }
  .who { font-size: 18px; font-weight: 600; color: #e8e8e8; }
  .tag { margin-left: 4px; color: #8a909b; font-weight: 400; }
  button { font: inherit; font-size: 13px; color: #dfe3ea; background: #2a2e36; cursor: pointer;
           border: 1px solid #3a3f49; border-radius: 6px; padding: 3px 12px; margin-left: 6px; }
  button:hover { background: #343944; }
  .link { background: none; border: none; color: #8a909b; padding: 0; }
  .link:hover, .link.armed { background: none; color: #ff4655; }
  .add { margin: 20px 4px 0; }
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

struct Item {
  std::wstring uuid, name, icon;
  std::wstring tier;  // rarity color, "#rrggbb"; empty if unknown
  long long vp = -1;
};

// A night market card. `vp` is the discounted price.
struct NightOffer : Item {
  std::wstring id;      // BonusOfferID: new for every night market, so it keys "revealed"
  long long base = -1;  // price before the discount
  int off = 0;          // discount, percent
};

// A card's picture and name, then `extra`, then its price row with the rarity dot.
std::wstring CardInside(const Item& it, const std::wstring& extra = L"") {
  std::wstring h = it.icon.empty() ? L"<div class=\"noimg\"></div>" : L"<img src=\"" + Esc(it.icon) + L"\" alt=\"\">";
  h += L"<div class=\"name\">" + Esc(it.name) + L"</div>" + extra;
  h += L"<div class=\"bottom\"><span class=\"vp\">" + (it.vp >= 0 ? Commas(it.vp) + L" VP" : L"") + L"</span>";
  if (!it.tier.empty()) h += L"<span class=\"dot\" style=\"background:" + it.tier + L"\"></span>";
  return h + L"</div>";
}

std::wstring Cards(const std::vector<Item>& items) {
  std::wstring cards;
  for (const auto& it : items) cards += L"<div class=\"card\">" + CardInside(it) + L"</div>";
  return L"<div class=\"grid\">" + cards + L"</div>";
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

// The skin a storefront offer sells, and its VP price.
Item OfferItem(const JsonObject& o) {
  Item it;
  JsonArray rewards = Arr(o, L"Rewards");
  if (rewards && rewards.Size() > 0 && rewards.GetAt(0).ValueType() == JsonValueType::Object)
    it.uuid = Str(rewards.GetAt(0).GetObject(), L"ItemID");
  if (it.uuid.empty()) it.uuid = Str(o, L"OfferID");
  it.vp = Vp(Obj(o, L"Cost"));
  return it;
}

std::wstring Lower(std::wstring s) {
  for (auto& c : s) c = std::towlower(c);
  return s;
}

// Skin level uuid (lowercase) -> rarity color "#rrggbb".
using TierMap = std::unordered_map<std::wstring, std::wstring>;

TierMap TiersFrom(const Rows& rows) {  // tiers.txt past its version line
  TierMap m;
  for (size_t i = 1; i < rows.size(); ++i)
    if (rows[i].size() == 2) m[rows[i][0]] = rows[i][1];
  return m;
}

// valorant-api.com keeps rarity on the skin, not on the skin level the store sells, so this takes
// the full skin list (~0.5 MB gzipped), once per game version `ver`. tiers.txt keeps the result:
// the version, then one "level uuid<TAB>color" per line. Safe to call from several threads.
std::shared_ptr<const TierMap> Tiers(const Http& http, const std::wstring& ver) {
  static std::mutex mu;
  static std::shared_ptr<const TierMap> kept;
  static std::wstring keptVer;
  std::lock_guard lock(mu);
  if (kept && keptVer == ver) return kept;
  const Rows rows = ReadRows(L"tiers.txt");
  const bool haveFile = !rows.empty() && !rows[0].empty();
  if (haveFile && (rows[0][0] == ver || ver == kFallbackVersion)) {
    kept = std::make_shared<const TierMap>(TiersFrom(rows));
    keptVer = ver;
    return kept;
  }

  auto skinsF = std::async(std::launch::async, [&] { return http.Send(L"GET", L"valorant-api.com", L"/v1/weapons/skins"); });
  std::unordered_map<std::wstring, std::wstring> colors;  // content tier uuid -> color
  if (JsonArray tiers = Arr(Parse(http.Send(L"GET", L"valorant-api.com", L"/v1/contenttiers").body), L"data")) {
    for (const auto& v : tiers) {
      if (v.ValueType() != JsonValueType::Object) continue;
      const std::wstring hex = Str(v.GetObject(), L"highlightColor").substr(0, 6);  // RRGGBBAA
      if (hex.size() == 6 && std::all_of(hex.begin(), hex.end(), [](wchar_t ch) { return std::iswxdigit(ch) != 0; }))
        colors[Str(v.GetObject(), L"uuid")] = L"#" + Lower(hex);
    }
  }
  TierMap m;
  if (JsonArray skins = Arr(Parse(skinsF.get().body), L"data")) {
    for (const auto& v : skins) {
      if (v.ValueType() != JsonValueType::Object) continue;
      JsonObject skin = v.GetObject();
      auto c = colors.find(Str(skin, L"contentTierUuid"));
      if (c == colors.end()) continue;
      if (JsonArray levels = Arr(skin, L"levels"))
        for (const auto& l : levels)
          if (l.ValueType() == JsonValueType::Object) m[Lower(Str(l.GetObject(), L"uuid"))] = c->second;
    }
  }
  if (m.empty()) {  // couldn't fetch: an older list beats none, and the next load tries again
    return std::make_shared<const TierMap>(haveFile ? TiersFrom(rows) : TierMap{});
  }
  Rows out{{ver}};
  for (const auto& [level, color] : m) out.push_back({level, color});
  WriteRows(L"tiers.txt", out);
  kept = std::make_shared<const TierMap>(std::move(m));
  keptVer = ver;
  return kept;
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
  size_t d1 = access.find(L'.'), d2 = access.find(L'.', d1 + 1);
  if (d1 == std::wstring::npos || d2 == std::wstring::npos) return {relogin};
  const std::wstring puuid = Str(Parse(B64UrlDecode(Utf8(access.substr(d1 + 1, d2 - d1 - 1)))), L"sub");
  if (puuid.empty()) return {relogin};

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
  if (ent.empty()) return {relogin};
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
  // Rarity colors (usually from tiers.txt) alongside too.
  auto tiersF = std::async(std::launch::async, [&] { return Tiers(http, ver); });
  Resp store = http.Send(L"POST", pdHost, L"/store/v3/storefront/" + puuid, pd, "{}");
  const JsonObject front = Parse(store.body);
  JsonArray offers = Arr(Obj(front, L"SkinsPanelLayout"), L"SingleItemStoreOffers");
  if (store.status != 200 || !offers) return {L"The store isn't available right now. Try again later."};

  Result r;
  for (const auto& v : offers)
    if (v.ValueType() == JsonValueType::Object) r.items.push_back(OfferItem(v.GetObject()));
  // The night market, when one is on: its offers wrap a regular one with the discount.
  const JsonObject bonus = Obj(front, L"BonusStore");
  if (JsonArray deals = Arr(bonus, L"BonusStoreOffers")) {
    for (const auto& v : deals) {
      if (v.ValueType() != JsonValueType::Object) continue;
      JsonObject o = v.GetObject();
      NightOffer n;
      static_cast<Item&>(n) = OfferItem(Obj(o, L"Offer"));
      n.base = n.vp;
      n.vp = Vp(Obj(o, L"DiscountCosts"));
      n.off = (int)std::lround(Num(o, L"DiscountPercent"));
      n.id = Str(o, L"BonusOfferID");
      if (n.id.empty()) n.id = n.uuid;
      r.night.push_back(std::move(n));
    }
  }
  if (!r.night.empty())
    r.nightEnd = std::time(nullptr) + (std::time_t)Num(bonus, L"BonusStoreRemainingDurationInSeconds");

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
    JsonObject data = Obj(Parse(skins[i].get().body), L"data");
    all[i]->name = Str(data, L"displayName");
    all[i]->icon = Str(data, L"displayIcon");
    if (all[i]->name.empty()) all[i]->name = L"Unknown skin";
    auto t = tiers->find(Lower(all[i]->uuid));
    if (t != tiers->end()) all[i]->tier = t->second;
  }

  r.puuid = puuid;
  JsonArray names = ParseArr(nameF.get().body);
  if (names && names.Size() > 0 && names.GetAt(0).ValueType() == JsonValueType::Object) {
    JsonObject me = names.GetAt(0).GetObject();
    r.name = Str(me, L"GameName");
    r.tag = Str(me, L"TagLine");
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
bool g_showingLoading = false;
unsigned g_pageSeq = 0;  // id of the page on screen; its height report must carry it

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
  if (puuid.empty()) return;
  const std::wstring prefix = puuid + L"\t";
  bool changed = false;
  for (auto it = g_revealed.begin(); it != g_revealed.end();) {
    const std::wstring& k = *it;
    const bool stale = k.rfind(prefix, 0) == 0 &&
                       std::none_of(night.begin(), night.end(),
                                    [&](const NightOffer& n) { return k.compare(prefix.size(), std::wstring::npos, n.id) == 0; });
    if (stale) {
      it = g_revealed.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  if (changed) SaveRevealed();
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
        ComPtr<ICoreWebView2Controller2> c2;
        if (SUCCEEDED(c.As(&c2))) c2->put_DefaultBackgroundColor({255, 14, 16, 20});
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
  if (!a.awaiting || url.rfind(kRedirect, 0) != 0) return false;
  size_t cut = url.find(L'#');
  if (cut == std::wstring::npos) cut = url.find(L'?');
  if (cut == std::wstring::npos) return false;
  const std::wstring frag = url.substr(cut + 1);
  std::wstring access = Param(frag, L"access_token"), idToken = Param(frag, L"id_token");
  if (access.empty()) return false;
  a.awaiting = false;
  Defer([profile = a.profile, seq = a.authSeq, access = std::move(access), idToken = std::move(idToken)] {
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

// "Ends in 4d 12h", "Ends in 5h 20m" or "Ends in 20m".
std::wstring EndsIn(std::time_t end) {
  const long long s = std::max<long long>(end - std::time(nullptr), 60);
  const long long d = s / 86400, h = s % 86400 / 3600, m = s % 3600 / 60;
  if (d > 0) return L"Ends in " + std::to_wstring(d) + L"d " + std::to_wstring(h) + L"h";
  if (h > 0) return L"Ends in " + std::to_wstring(h) + L"h " + std::to_wstring(m) + L"m";
  return L"Ends in " + std::to_wstring(m) + L"m";
}

// The account's night market, if one is on: each card face down until it's clicked once.
std::wstring NightMarket(const Account& a) {
  if (a.night.empty() || a.nightEnd <= std::time(nullptr)) return L"";
  std::wstring cards;
  for (const NightOffer& n : a.night) {
    std::wstring was;
    if (n.base > n.vp && n.vp >= 0) {
      was = L"<div class=\"was\"><s>" + Commas(n.base) + L"</s>" +
            (n.off > 0 ? L"<span class=\"off\">-" + std::to_wstring(n.off) + L"%</span>" : L"") + L"</div>";
    }
    cards += L"<div class=\"flip" + std::wstring(Revealed(a, n) ? L" open" : L"") + L"\" data-id=\"" + Esc(n.id) +
             L"\"" + (n.tier.empty() ? L"" : L" style=\"--tier:" + n.tier + L"\"") +
             L"><div class=\"face back\">REVEAL</div><div class=\"face front card\">" + CardInside(n, was) +
             L"</div></div>";
  }
  return L"<div class=\"nm\"><div class=\"nm-head\"><span class=\"nm-title\">NIGHT MARKET</span>"
         L"<span class=\"nm-ends\">" + EndsIn(a.nightEnd) + L"</span></div><div class=\"grid\">" + cards +
         L"</div></div>";
}

// One section per account: its daily store in a row of four cards, then its night market.
// `seq` tags the page's height report.
std::wstring AccountsPage(const std::vector<Account*>& shown, unsigned seq) {
  std::wstring body;
  for (const Account* a : shown) {
    const std::wstring p = Esc(a->profile);
    const std::wstring who =
        a->name.empty() ? L"Riot account"
                        : Esc(a->name) + (a->tag.empty() ? L"" : L"<span class=\"tag\">#" + Esc(a->tag) + L"</span>");
    body += L"<section><div class=\"head\"><div class=\"who\">" + who +
            L"</div><button class=\"link\" data-msg=\"remove:" + p +
            L"\" data-confirm=\"Click again to remove\">Remove</button></div>";
    switch (a->state) {
      case State::Ready:
        body += Cards(a->items) + NightMarket(*a);
        break;
      case State::Loading:
        body += L"<p>Loading...</p>";
        break;
      case State::SignedOut:
        body += L"<p>Signed out.<button data-msg=\"signin:" + p + L"\">Sign in</button></p>";
        break;
      case State::Failed:
        body += L"<p>" + Esc(a->error) + L"<button data-msg=\"retry:" + p + L"\">Retry</button></p>";
        break;
    }
    body += L"</section>";
  }
  body += L"<button class=\"add\" data-msg=\"add\">+ Add account</button>";
  // A face-down card turns over and says so; buttons speak through data-msg; Remove asks for a
  // second click. Card images have a fixed CSS height, so the layout is final here: report it for
  // FitClient.
  body += LR"JS(<script>
document.onclick = e => {
  const f = e.target.closest('.flip:not(.open)');
  if (f) {
    f.classList.add('open');
    chrome.webview.postMessage('reveal:' + f.dataset.id);
    return;
  }
  const b = e.target.closest('button[data-msg]');
  if (!b) return;
  if (b.dataset.confirm && !b.classList.contains('armed')) {
    const text = b.textContent;
    b.classList.add('armed');
    b.textContent = b.dataset.confirm;
    setTimeout(() => { b.classList.remove('armed'); b.textContent = text; }, 3000);
    return;
  }
  chrome.webview.postMessage(b.dataset.msg);
};
chrome.webview.postMessage('h:)JS" +
          std::to_wstring(seq) + LR"JS(:' + Math.ceil(document.body.getBoundingClientRect().height));
</script>)JS";
  return Page(body);
}

void ShowPage(const std::wstring& html, bool loading) {
  g_showingLoading = loading;
  g_view->NavigateToString(html.c_str());
}

void ShowLoading() {
  if (g_showingLoading) return;
  ++g_pageSeq;  // a late report from the page it replaces no longer counts
  FitClient(kLoadW, kLoadH);
  ShowPage(LoadingPage(), true);
}

// Brings the store page up to date with the accounts. Waits while a sign-in page is on screen.
void Render() {
  if (!g_view || g_signingIn) return;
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
  ShowPage(AccountsPage(shown, ++g_pageSeq), false);
}

// Messages from the store page: "h:<page seq>:<height>" once per page, "reveal:<BonusOfferID>"
// when a night market card is turned over, and its buttons' data-msg.
// Only this WebView has the handler; the sign-in pages can't talk to the app.
HRESULT OnPageMessage(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* e) {
  LPWSTR raw = nullptr;
  e->TryGetWebMessageAsString(&raw);
  const std::wstring m = TakeStr(raw);
  if (m.rfind(L"h:", 0) == 0) {
    wchar_t* end = nullptr;
    const unsigned long seq = std::wcstoul(m.c_str() + 2, &end, 10);
    if (!g_signingIn && seq == g_pageSeq && *end == L':') FitClient(0, _wtoi(end + 1));
    return S_OK;
  }
  Defer([m] {
    if (m == L"add") {
      AddAccount();
      return;
    }
    if (m.rfind(L"reveal:", 0) == 0) {  // the page has already turned the card: just remember it
      const std::wstring id = m.substr(7);
      for (const auto& a : g_accounts) {
        for (const NightOffer& n : a->night) {
          if (n.id == id && !a->puuid.empty()) {
            g_revealed.insert(a->puuid + L"\t" + id);
            SaveRevealed();
            return;
          }
        }
      }
      return;
    }
    const size_t colon = m.find(L':');
    if (colon == std::wstring::npos) return;
    Account* a = Find(m.substr(colon + 1));
    if (!a || !a->saved || g_signingIn) return;
    const std::wstring verb = m.substr(0, colon);
    if (verb == L"signin") {
      SignIn(*a);
    } else if (verb == L"retry") {
      StartAuth(*a, false);
      Render();
    } else if (verb == L"remove") {
      RemoveAccount(*a);
    }
  });
  return S_OK;
}

HRESULT OnEnvironment(HRESULT hr, ICoreWebView2Environment* env) {
  if (SUCCEEDED(hr) && env) ComPtr<ICoreWebView2Environment>(env).As(&g_env);
  if (!g_env) {  // missing, or too old for profiles
    Fatal(kNeedRuntime);
    PostQuitMessage(1);
    return S_OK;
  }
  for (const auto& a : g_accounts) StartAuth(*a, false);
  CreateController(kViewProfile, [](ICoreWebView2Controller* c) {
    if (c) c->get_CoreWebView2(&g_view);
    if (!g_view) {
      Fatal(L"WebView2 failed to start.");
      PostQuitMessage(1);
      return;
    }
    g_viewCtl = c;
    g_viewCtl->put_IsVisible(TRUE);
    EventRegistrationToken t;
    g_view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(OnPageMessage).Get(), &t);
    Render();
  });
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
