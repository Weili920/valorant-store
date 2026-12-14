// Pure logic of valorant-store: reading what Riot and valorant-api.com send back, the sign-in
// redirect, the data files' text, and the JSON the page gets. No window, files or network here,
// so tests/core.test.cpp checks all of it (build.ps1 -Test). JSON is read with Windows.Data.Json:
// call from a WinRT-initialized thread.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef GetObject  // windows.h macro would rename JsonValue::GetObject

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace core {

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValueType;

constexpr auto npos = std::wstring::npos;
constexpr wchar_t kVpUuid[] = L"85ad13f7-3d1b-5128-9eb2-7cde8abe3cf8";

// ---------- strings ----------
inline std::wstring Wide(std::string_view s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

inline std::string Utf8(std::wstring_view w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

inline std::wstring Lower(std::wstring s) {
  for (auto& c : s) c = std::towlower(c);
  return s;
}

// `s` cut at every `sep`: "a\tb" -> {"a", "b"}, "" -> {""}.
inline std::vector<std::wstring> Split(std::wstring_view s, wchar_t sep) {
  std::vector<std::wstring> parts;
  for (size_t pos = 0;;) {
    const size_t end = s.find(sep, pos);
    parts.emplace_back(s.substr(pos, end == npos ? npos : end - pos));
    if (end == npos) return parts;
    pos = end + 1;
  }
}

// Value of `key` in an a=1&b=2 query/fragment string.
inline std::wstring Param(const std::wstring& q, const wchar_t* key) {
  const std::wstring k = std::wstring(key) + L"=";
  for (size_t pos = 0; pos < q.size();) {
    size_t end = q.find(L'&', pos);
    if (end == npos) end = q.size();
    if (q.compare(pos, k.size(), k) == 0) return q.substr(pos + k.size(), end - pos - k.size());
    pos = end + 1;
  }
  return {};
}

inline std::string B64UrlDecode(std::string_view in) {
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

// ---------- JSON in (null/empty on any shape mismatch) ----------
inline JsonObject Parse(const std::string& body) {
  JsonObject o{nullptr};
  if (!body.empty() && !JsonObject::TryParse(winrt::to_hstring(body), o)) o = nullptr;
  return o;
}

inline JsonArray ParseArr(const std::string& body) {
  JsonArray a{nullptr};
  if (!body.empty() && !JsonArray::TryParse(winrt::to_hstring(body), a)) a = nullptr;
  return a;
}

inline JsonObject Obj(const JsonObject& o, const wchar_t* k) {
  if (!o || !o.HasKey(k)) return nullptr;
  auto v = o.Lookup(k);
  return v.ValueType() == JsonValueType::Object ? v.GetObject() : nullptr;
}

inline JsonArray Arr(const JsonObject& o, const wchar_t* k) {
  if (!o || !o.HasKey(k)) return nullptr;
  auto v = o.Lookup(k);
  return v.ValueType() == JsonValueType::Array ? v.GetArray() : nullptr;
}

inline std::wstring Str(const JsonObject& o, const wchar_t* k) {
  if (!o || !o.HasKey(k)) return {};
  auto v = o.Lookup(k);
  return v.ValueType() == JsonValueType::String ? std::wstring(v.GetString()) : std::wstring{};
}

inline double Num(const JsonObject& o, const wchar_t* k, double fallback = 0) {
  if (!o || !o.HasKey(k)) return fallback;
  auto v = o.Lookup(k);
  return v.ValueType() == JsonValueType::Number ? v.GetNumber() : fallback;
}

// ---------- data files ----------
// The text files in the data folder: one row per line, fields separated by tabs. Blank lines are
// skipped, Windows line ends are fine.
using Rows = std::vector<std::vector<std::wstring>>;

inline Rows ParseRows(std::wstring_view text) {
  Rows rows;
  for (std::wstring line : Split(text, L'\n')) {
    if (!line.empty() && line.back() == L'\r') line.pop_back();
    if (!line.empty()) rows.push_back(Split(line, L'\t'));
  }
  return rows;
}

inline std::wstring JoinRows(const Rows& rows) {
  std::wstring text;
  for (const auto& row : rows) {
    for (size_t i = 0; i < row.size(); ++i) text += (i ? L"\t" : L"") + row[i];
    text += L'\n';
  }
  return text;
}

// ---------- sign-in ----------
struct Tokens {
  std::wstring access, id;  // access is empty when there were none
};

// Riot hands the tokens back in the fragment (or query) of its redirect to `redirect`.
inline Tokens TokensFrom(const std::wstring& url, std::wstring_view redirect) {
  if (!url.starts_with(redirect)) return {};
  size_t cut = url.find(L'#');
  if (cut == npos) cut = url.find(L'?');
  if (cut == npos) return {};
  const std::wstring frag = url.substr(cut + 1);
  return {Param(frag, L"access_token"), Param(frag, L"id_token")};
}

// The player's id (PUUID): the "sub" claim of the access token, a JWT. Empty if unreadable.
inline std::wstring PuuidOf(const std::wstring& access) {
  const size_t d1 = access.find(L'.');
  const size_t d2 = d1 == npos ? npos : access.find(L'.', d1 + 1);
  if (d2 == npos) return {};
  return Str(Parse(B64UrlDecode(Utf8(access.substr(d1 + 1, d2 - d1 - 1)))), L"sub");
}

// The pd.<shard>.a.pvp.net shard for Riot's region; an unknown region counts as ap.
inline std::wstring ShardOf(const std::wstring& region) {
  if (region.empty()) return L"ap";
  if (region == L"latam" || region == L"br") return L"na";
  return region;
}

// ---------- store ----------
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

// VP price from a Cost dict: the known VP id if present, else its single currency
// (Riot's live VP id has differed from the documented one).
inline long long Vp(const JsonObject& cost) {
  if (!cost || cost.Size() == 0) return -1;
  auto num = [](const auto& v) { return v.ValueType() == JsonValueType::Number ? (long long)v.GetNumber() : -1LL; };
  if (cost.HasKey(kVpUuid)) return num(cost.Lookup(kVpUuid));
  if (cost.Size() == 1) return num(cost.First().Current().Value());
  return -1;
}

// The skin a storefront offer sells, and its VP price.
inline Item OfferItem(const JsonObject& o) {
  Item it;
  JsonArray rewards = Arr(o, L"Rewards");
  if (rewards && rewards.Size() > 0 && rewards.GetAt(0).ValueType() == JsonValueType::Object)
    it.uuid = Str(rewards.GetAt(0).GetObject(), L"ItemID");
  if (it.uuid.empty()) it.uuid = Str(o, L"OfferID");
  it.vp = Vp(Obj(o, L"Cost"));
  return it;
}

struct Storefront {
  std::vector<Item> items;        // the daily store; names, pictures and rarity still empty
  std::vector<NightOffer> night;  // empty when there's no night market
  long long nightLeft = 0;        // seconds until the night market ends
};

// The storefront call's answer. False if it has no daily store in it.
inline bool ParseStorefront(const std::string& body, Storefront& out) {
  out = {};
  const JsonObject front = Parse(body);
  JsonArray offers = Arr(Obj(front, L"SkinsPanelLayout"), L"SingleItemStoreOffers");
  if (!offers) return false;
  for (const auto& v : offers)
    if (v.ValueType() == JsonValueType::Object) out.items.push_back(OfferItem(v.GetObject()));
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
      out.night.push_back(std::move(n));
    }
  }
  if (!out.night.empty()) out.nightLeft = (long long)Num(bonus, L"BonusStoreRemainingDurationInSeconds");
  return true;
}

// ---------- skin names and rarity ----------
// valorant-api.com language for skin names from a BCP-47 tag (the top of the user's preferred
// languages). valorant-api.com serves only these; anything else gets English.
inline std::wstring SkinLanguageFor(const std::wstring& loc) {
  const std::wstring lang = loc.substr(0, loc.find(L'-'));
  if (lang == L"zh")
    return loc == L"zh-CN" || loc == L"zh-SG" || loc.find(L"Hans") != npos ? L"zh-CN" : L"zh-TW";
  if (lang == L"es") return loc == L"es-ES" ? L"es-ES" : L"es-MX";
  for (const wchar_t* s : {L"ar-AE", L"de-DE", L"fr-FR", L"id-ID", L"it-IT", L"ja-JP", L"ko-KR",
                           L"pl-PL", L"pt-BR", L"ru-RU", L"th-TH", L"tr-TR", L"vi-VN"})
    if (lang == std::wstring(s, 2)) return s;
  return L"en-US";
}

// Skin level uuid (lowercase) -> rarity color "#rrggbb".
using TierMap = std::unordered_map<std::wstring, std::wstring>;

// tiers.txt: the game version on its first line, then one "level uuid<TAB>color" per line.
inline TierMap TiersFrom(const Rows& rows) {
  TierMap m;
  for (size_t i = 1; i < rows.size(); ++i)
    if (rows[i].size() == 2) m[rows[i][0]] = rows[i][1];
  return m;
}

// valorant-api.com's /v1/contenttiers: content tier uuid -> its color "#rrggbb".
inline std::unordered_map<std::wstring, std::wstring> TierColors(const std::string& body) {
  std::unordered_map<std::wstring, std::wstring> colors;
  if (JsonArray tiers = Arr(Parse(body), L"data")) {
    for (const auto& v : tiers) {
      if (v.ValueType() != JsonValueType::Object) continue;
      const std::wstring hex = Str(v.GetObject(), L"highlightColor").substr(0, 6);  // RRGGBBAA
      if (hex.size() == 6 && std::all_of(hex.begin(), hex.end(), [](wchar_t ch) { return std::iswxdigit(ch) != 0; }))
        colors[Str(v.GetObject(), L"uuid")] = L"#" + Lower(hex);
    }
  }
  return colors;
}

// valorant-api.com keeps rarity on the skin, not on the skin level the store sells: from its full
// skin list (/v1/weapons/skins), every level of a skin with a known tier gets that tier's color.
inline TierMap LevelTiers(const std::string& body, const std::unordered_map<std::wstring, std::wstring>& colors) {
  TierMap m;
  if (JsonArray skins = Arr(Parse(body), L"data")) {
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
  return m;
}

// ---------- night market cards turned over ----------
// Kept as "puuid<TAB>BonusOfferID". Forgets `puuid`'s cards that aren't in `night`: those of a
// market that has ended. True if any went.
inline bool Prune(std::set<std::wstring>& revealed, const std::wstring& puuid, const std::vector<NightOffer>& night) {
  if (puuid.empty()) return false;
  const std::wstring prefix = puuid + L"\t";
  bool changed = false;
  for (auto it = revealed.begin(); it != revealed.end();) {
    const std::wstring& k = *it;
    const bool stale = k.starts_with(prefix) &&
                       std::none_of(night.begin(), night.end(),
                                    [&](const NightOffer& n) { return k.compare(prefix.size(), npos, n.id) == 0; });
    if (stale) {
      it = revealed.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  return changed;
}

// ---------- JSON out (for the page) ----------
inline std::wstring JsonStr(std::wstring_view s) {
  std::wstring o = L"\"";
  for (wchar_t c : s) {
    switch (c) {
      case L'"': o += L"\\\""; break;
      case L'\\': o += L"\\\\"; break;
      case L'\n': o += L"\\n"; break;
      case L'\r': o += L"\\r"; break;
      case L'\t': o += L"\\t"; break;
      default:
        if (c < 0x20) {  // by hand: swprintf would add ~25 KB of CRT to the exe
          o += L"\\u00";
          o += L"0123456789abcdef"[c >> 4];
          o += L"0123456789abcdef"[c & 15];
        } else {
          o += c;
        }
    }
  }
  return o + L"\"";
}

// A daily store card: {"name","icon","tier","vp"} (vp -1: unknown).
inline std::wstring ItemJson(const Item& it) {
  return L"{\"name\":" + JsonStr(it.name) + L",\"icon\":" + JsonStr(it.icon) + L",\"tier\":" + JsonStr(it.tier) +
         L",\"vp\":" + std::to_wstring(it.vp) + L"}";
}

// A night market card: a daily store card's fields, plus its id, price before the discount,
// discount and whether it has been turned over.
inline std::wstring NightJson(const NightOffer& n, bool open) {
  std::wstring j = ItemJson(n);
  j.pop_back();
  return j + L",\"id\":" + JsonStr(n.id) + L",\"base\":" + std::to_wstring(n.base) + L",\"off\":" +
         std::to_wstring(n.off) + L",\"open\":" + (open ? L"true" : L"false") + L"}";
}

}  // namespace core
