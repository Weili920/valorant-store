// Tests of src/core.h. Run from the repo root: powershell -ExecutionPolicy Bypass -File build.ps1 -Test
#include <cstdio>

#include "core.h"

static int g_fail = 0, g_pass = 0;

// Variadic, so a condition may hold braces with commas.
#define CHECK(...)                                                      \
  do {                                                                  \
    if (__VA_ARGS__) {                                                  \
      g_pass++;                                                         \
    } else {                                                            \
      g_fail++;                                                         \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #__VA_ARGS__); \
    }                                                                   \
  } while (0)

using namespace core;
using Strings = std::vector<std::wstring>;

static void Text() {
  CHECK(Wide("\xE5\xA4\x9C") == L"夜");
  CHECK(Utf8(L"夜") == "\xE5\xA4\x9C");
  CHECK(Split(L"a\tb\t", L'\t') == Strings{L"a", L"b", L""});
  CHECK(Split(L"", L'\t') == Strings{L""});
  CHECK(Param(L"a=1&access_token=xyz&b=2", L"access_token") == L"xyz");
  CHECK(Param(L"xaccess_token=1&access_token=2", L"access_token") == L"2");
  CHECK(Param(L"a=1", L"access_token").empty());
  CHECK(B64UrlDecode("eyJzdWIiOiJhYmMifQ") == "{\"sub\":\"abc\"}");
  CHECK(B64UrlDecode("eyJzdWIiOiJhYmMifQ==") == "{\"sub\":\"abc\"}");
  CHECK(B64UrlDecode("-_-_") == "\xFB\xFF\xBF");
}

static void Files() {
  CHECK(ParseRows(L"a\tb\r\n\nc\n") == Rows{{L"a", L"b"}, {L"c"}});
  CHECK(ParseRows(L"acc-1\tpuuid\tName\t\n") == Rows{{L"acc-1", L"puuid", L"Name", L""}});
  CHECK(ParseRows(L"").empty());
  CHECK(JoinRows({{L"a", L"b"}, {L"c"}}) == L"a\tb\nc\n");
  const Rows rows = {{L"a", L"夜", L""}, {L"x"}};
  CHECK(ParseRows(JoinRows(rows)) == rows);
  CHECK(TiersFrom({{L"release-10.00"}, {L"lvl", L"#ff0000"}, {L"bad"}}) == TierMap{{L"lvl", L"#ff0000"}});
  CHECK(TiersFrom({}).empty());
}

static void SignIn() {
  const std::wstring redirect = L"https://playvalorant.com/opt_in";
  Tokens t = TokensFrom(redirect + L"#access_token=AT&scope=x&id_token=IT&token_type=Bearer", redirect);
  CHECK(t.access == L"AT" && t.id == L"IT");
  t = TokensFrom(redirect + L"?access_token=AT", redirect);
  CHECK(t.access == L"AT" && t.id.empty());
  CHECK(TokensFrom(L"https://auth.riotgames.com/login#access_token=AT", redirect).access.empty());
  CHECK(TokensFrom(redirect, redirect).access.empty());
  CHECK(PuuidOf(L"head.eyJzdWIiOiJhYmMifQ.sig") == L"abc");
  CHECK(PuuidOf(L"head.eyJzdWIiOiJhYmMifQ==.sig") == L"abc");
  CHECK(PuuidOf(L"no-dots").empty());
  CHECK(PuuidOf(L"one.dot").empty());
  CHECK(PuuidOf(L"head.bm90IGpzb24.sig").empty());  // "not json"
  CHECK(ShardOf(L"") == L"ap");
  CHECK(ShardOf(L"latam") == L"na");
  CHECK(ShardOf(L"br") == L"na");
  CHECK(ShardOf(L"eu") == L"eu");
  CHECK(ShardOf(L"kr") == L"kr");
}

static void Store() {
  const std::string vp = "\"85ad13f7-3d1b-5128-9eb2-7cde8abe3cf8\"";
  const std::string body =
      "{\"SkinsPanelLayout\":{\"SingleItemStoreOffers\":["
      "{\"OfferID\":\"o1\",\"Cost\":{" + vp + ":1775},\"Rewards\":[{\"ItemTypeID\":\"t\",\"ItemID\":\"skin-1\"}]},"
      "{\"OfferID\":\"o2\",\"Cost\":{\"other\":875},\"Rewards\":[]},"
      "{\"OfferID\":\"o3\",\"Cost\":{\"a\":1,\"b\":2}},"
      "\"junk\"]},"
      "\"BonusStore\":{\"BonusStoreOffers\":["
      "{\"BonusOfferID\":\"b1\",\"Offer\":{\"OfferID\":\"o4\",\"Cost\":{" + vp + ":3550},"
      "\"Rewards\":[{\"ItemID\":\"skin-4\"}]},\"DiscountPercent\":33.4,\"DiscountCosts\":{" + vp + ":2364}},"
      "{\"Offer\":{\"OfferID\":\"o5\"}}"
      "],\"BonusStoreRemainingDurationInSeconds\":3600}}";
  Storefront f;
  CHECK(ParseStorefront(body, f));
  CHECK(f.items.size() == 3);
  if (f.items.size() == 3) {
    CHECK(f.items[0].uuid == L"skin-1" && f.items[0].vp == 1775);
    CHECK(f.items[1].uuid == L"o2" && f.items[1].vp == 875);  // no reward: the offer id; one currency
    CHECK(f.items[2].uuid == L"o3" && f.items[2].vp == -1);   // two currencies, neither VP
  }
  CHECK(f.night.size() == 2);
  if (f.night.size() == 2) {
    const NightOffer& n = f.night[0];
    CHECK(n.id == L"b1" && n.uuid == L"skin-4" && n.base == 3550 && n.vp == 2364 && n.off == 33);
    CHECK(f.night[1].id == L"o5" && f.night[1].vp == -1);  // no BonusOfferID: keyed by the offer
  }
  CHECK(f.nightLeft == 3600);

  CHECK(ParseStorefront("{\"SkinsPanelLayout\":{\"SingleItemStoreOffers\":[]}}", f));
  CHECK(f.items.empty() && f.night.empty() && f.nightLeft == 0);
  CHECK(!ParseStorefront("{}", f));
  CHECK(!ParseStorefront("<html>busy</html>", f));
  CHECK(!ParseStorefront("", f));
}

static void Rarity() {
  CHECK(SkinLanguageFor(L"zh-Hant-TW") == L"zh-TW");
  CHECK(SkinLanguageFor(L"zh-TW") == L"zh-TW");
  CHECK(SkinLanguageFor(L"zh-HK") == L"zh-TW");
  CHECK(SkinLanguageFor(L"zh-Hans-CN") == L"zh-CN");
  CHECK(SkinLanguageFor(L"zh-CN") == L"zh-CN");
  CHECK(SkinLanguageFor(L"zh-SG") == L"zh-CN");
  CHECK(SkinLanguageFor(L"es-ES") == L"es-ES");
  CHECK(SkinLanguageFor(L"es-419") == L"es-MX");
  CHECK(SkinLanguageFor(L"ja") == L"ja-JP");
  CHECK(SkinLanguageFor(L"pt-PT") == L"pt-BR");
  CHECK(SkinLanguageFor(L"en-GB") == L"en-US");
  CHECK(SkinLanguageFor(L"nl-NL") == L"en-US");
  CHECK(SkinLanguageFor(L"") == L"en-US");

  const auto colors = TierColors(
      "{\"data\":[{\"uuid\":\"t1\",\"highlightColor\":\"5A9FE2FF\"},"
      "{\"uuid\":\"t2\",\"highlightColor\":\"zzzzzzff\"},{\"uuid\":\"t3\"},{\"uuid\":\"t4\",\"highlightColor\":\"abc\"}]}");
  CHECK(colors == std::unordered_map<std::wstring, std::wstring>{{L"t1", L"#5a9fe2"}});
  CHECK(TierColors("oops").empty());
  const TierMap levels = LevelTiers(
      "{\"data\":[{\"contentTierUuid\":\"t1\",\"levels\":[{\"uuid\":\"L1-ABC\"},{\"uuid\":\"l2\"}]},"
      "{\"contentTierUuid\":null,\"levels\":[{\"uuid\":\"l3\"}]},"
      "{\"contentTierUuid\":\"t2\",\"levels\":[{\"uuid\":\"l4\"}]}]}",
      colors);
  CHECK(levels == TierMap{{L"l1-abc", L"#5a9fe2"}, {L"l2", L"#5a9fe2"}});
}

static void Revealed() {
  std::set<std::wstring> r = {L"p1\tb1", L"p1\told", L"p2\told", L"p10\tx"};
  NightOffer b1;
  b1.id = L"b1";
  CHECK(Prune(r, L"p1", {b1}));
  CHECK(r == std::set<std::wstring>{L"p1\tb1", L"p2\told", L"p10\tx"});
  CHECK(!Prune(r, L"p1", {b1}));
  CHECK(!Prune(r, L"", {}));
  CHECK(Prune(r, L"p1", {}));  // the market ended
  CHECK(r == std::set<std::wstring>{L"p2\told", L"p10\tx"});
}

static void Json() {
  CHECK(JsonStr(L"a\"b\\c\nd\x01") == L"\"a\\\"b\\\\c\\nd\\u0001\"");
  CHECK(JsonStr(L"夜</script>") == L"\"夜</script>\"");
  Item it;
  it.name = L"Prime \"Vandal\"";
  it.icon = L"https://x/y.png";
  it.tier = L"#5a9fe2";
  it.vp = 1775;
  CHECK(ItemJson(it) == L"{\"name\":\"Prime \\\"Vandal\\\"\",\"icon\":\"https://x/y.png\",\"tier\":\"#5a9fe2\",\"vp\":1775}");
  NightOffer n;
  n.name = L"Knife";
  n.vp = 2364;
  n.base = 3550;
  n.off = 33;
  n.id = L"b1";
  CHECK(NightJson(n, true) ==
        L"{\"name\":\"Knife\",\"icon\":\"\",\"tier\":\"\",\"vp\":2364,\"id\":\"b1\",\"base\":3550,\"off\":33,\"open\":true}");
}

int main() {
  winrt::init_apartment();
  Text();
  Files();
  SignIn();
  Store();
  Rarity();
  Revealed();
  Json();
  std::printf("%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
