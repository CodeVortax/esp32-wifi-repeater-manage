// Host tests: apps (domain matching, IP memory), dns_parse, shaper.
#include "apps.h"
#include "dns_parse.h"
#include "shaper.h"
#include "adblock.h"
#include "blocklist_data.h"
#include <fstream>
#include <random>
#include <cstdio>
#include <cstring>
#include <vector>
#include "blockring.h"
#include "blocklog.h"
#include "history_logic.h"
#include "channel_score.h"
#include "dns_cache.h"
#include "schedule_logic.h"
#include "bootlog.h"
#include <string>

static int failures = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_APP(domain, expect) do { uint8_t got = apps_classifyDomain(domain); checks++; \
    if (got != (expect)) { failures++; printf("FAIL %s:%d  %s -> %s (wanted %s)\n", __FILE__, __LINE__, domain, apps_name(got), apps_name(expect)); } } while (0)

static uint32_t ip4(int a, int b, int c, int d) { return (uint32_t)a | ((uint32_t)b << 8) | ((uint32_t)c << 16) | ((uint32_t)d << 24); }

// ---- tiny DNS reply builder ----
static void putName(std::vector<uint8_t> &p, const std::string &name) {
    size_t i = 0;
    while (i < name.size()) {
        size_t dot = name.find('.', i);
        if (dot == std::string::npos) dot = name.size();
        p.push_back((uint8_t)(dot - i));
        for (size_t k = i; k < dot; k++) p.push_back((uint8_t)name[k]);
        i = dot + 1;
    }
    p.push_back(0);
}
static void put16(std::vector<uint8_t> &p, int v) { p.push_back(v >> 8); p.push_back(v & 0xFF); }
static void put32(std::vector<uint8_t> &p, uint32_t v) { for (int i = 3; i >= 0; i--) p.push_back((v >> (8 * i)) & 0xFF); }

static std::vector<uint8_t> makeQuery(const std::string &name) {
    std::vector<uint8_t> p = {0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0};
    putName(p, name); put16(p, 1); put16(p, 1);
    return p;
}
// reply: question, optional CNAME chain (compressed pointer to the question for the first name), then A records
static std::vector<uint8_t> makeReply(const std::string &q, const std::vector<std::string> &cnames, const std::vector<uint32_t> &ips) {
    std::vector<uint8_t> p = {0x12, 0x34, 0x81, 0x80, 0, 1};
    put16(p, (int)(cnames.size() + ips.size())); put16(p, 0); put16(p, 0);
    putName(p, q); put16(p, 1); put16(p, 1);
    for (const auto &c : cnames) {
        p.push_back(0xC0); p.push_back(12);               // owner: pointer to the question name
        put16(p, 5); put16(p, 1); put32(p, 60);
        std::vector<uint8_t> rd; putName(rd, c);
        put16(p, (int)rd.size()); p.insert(p.end(), rd.begin(), rd.end());
    }
    for (uint32_t ip : ips) {
        p.push_back(0xC0); p.push_back(12);
        put16(p, 1); put16(p, 1); put32(p, 60); put16(p, 4);
        for (int i = 0; i < 4; i++) p.push_back((ip >> (8 * i)) & 0xFF);   // keep the in-memory byte order
    }
    return p;
}

static void testClassify() {
    CHECK_APP("www.youtube.com", APP_YOUTUBE);
    CHECK_APP("rr3---sn-p5qlsn7e.googlevideo.com", APP_YOUTUBE);
    CHECK_APP("music.youtube.com", APP_YTMUSIC);               // longer suffix wins
    CHECK_APP("i.ytimg.com", APP_YOUTUBE);
    CHECK_APP("v16-webapp.tiktokcdn.com", APP_TIKTOK);
    CHECK_APP("api16-normal-c-alisg.tiktokv.com", APP_TIKTOK);
    CHECK_APP("mmg.whatsapp.net", APP_WHATSAPP);
    CHECK_APP("e1.whatsapp.net", APP_WHATSAPP);
    CHECK_APP("scontent-cai1-1.xx.fbcdn.net", APP_FACEBOOK);
    CHECK_APP("scontent.cdninstagram.com", APP_INSTAGRAM);
    CHECK_APP("app.snapchat.com", APP_SNAPCHAT);
    CHECK_APP("cf-st.sc-cdn.net", APP_SNAPCHAT);
    CHECK_APP("web.telegram.org", APP_TELEGRAM);
    CHECK_APP("occ-0-1234.nflxvideo.net", APP_NETFLIX);
    CHECK_APP("i.scdn.co", APP_SPOTIFY);
    CHECK_APP("meet.google.com", APP_MEET);
    CHECK_APP("gemini.google.com", APP_AI);
    CHECK_APP("www.google.com", APP_GOOGLE);
    CHECK_APP("play.googleapis.com", APP_PLAYSTORE);
    CHECK_APP("edgedl.me.gvt1.com", APP_PLAYSTORE);
    CHECK_APP("tlu.dl.delivery.mp.microsoft.com", APP_WINUPDATE);
    CHECK_APP("t.co", APP_XTWITTER);
    CHECK_APP("WWW.YouTube.COM.", APP_YOUTUBE);                // case and trailing dot
    // The match must stop at a label boundary.
    CHECK_APP("notyoutube.com", APP_OTHER);
    CHECK_APP("fakefb.com", APP_OTHER);
    CHECK_APP("dt.co", APP_OTHER);
    CHECK_APP("example.org", APP_OTHER);
    CHECK_APP("", APP_OTHER);
    CHECK(apps_category(APP_YOUTUBE) == CAT_VIDEO);
    CHECK(apps_category(APP_WHATSAPP) == CAT_MESSAGING);
    CHECK(apps_category(APP_STEAM) == CAT_GAMING);
    CHECK(apps_category(APP_WINUPDATE) == CAT_DOWNLOADS);
    CHECK(apps_isGeneric(APP_GOOGLE) && !apps_isGeneric(APP_YOUTUBE));
    for (int a = 0; a < APP_COUNT; a++) CHECK(apps_name(a) && apps_name(a)[0] && apps_category(a) < CAT_COUNT);
}

static void testCustomRules() {
    CHECK(apps_validSuffix("example.com") && apps_validSuffix("a-b.co.uk"));
    CHECK(!apps_validSuffix("nodot") && !apps_validSuffix("Upper.com") && !apps_validSuffix(".lead.com") &&
          !apps_validSuffix("trail.") && !apps_validSuffix("dou..ble.com") && !apps_validSuffix("sp ace.com") && !apps_validSuffix("ab"));
    CHECK_APP("cdn.example-games.com", APP_OTHER);
    CHECK(apps_customAdd("example-games.com", APP_OTHERGAMES));
    CHECK_APP("cdn.example-games.com", APP_OTHERGAMES);
    CHECK(apps_customAdd("example-games.com", APP_ROBLOX));    // same suffix: replaced, not duplicated
    CHECK_APP("example-games.com", APP_ROBLOX);
    CHECK(apps_customAdd("youtube.com", APP_OTHERVIDEO));      // the user's rule beats the built-in one
    CHECK_APP("www.youtube.com", APP_OTHERVIDEO);
    AppRule list[MAX_CUSTOM_RULES];
    CHECK(apps_customList(list, MAX_CUSTOM_RULES) == 2);
    CHECK(apps_customRemove("youtube.com") && !apps_customRemove("youtube.com"));
    CHECK_APP("www.youtube.com", APP_YOUTUBE);
    CHECK(apps_customRemove("example-games.com"));
    CHECK(!apps_customAdd("bad", APP_ROBLOX) && !apps_customAdd("ok.com", APP_COUNT));
    for (int i = 0; i < MAX_CUSTOM_RULES; i++) { char s[32]; snprintf(s, sizeof(s), "rule%d.example", i); CHECK(apps_customAdd(s, APP_EA)); }
    CHECK(!apps_customAdd("onetoomany.example", APP_EA));      // table full
    for (int i = 0; i < MAX_CUSTOM_RULES; i++) { char s[32]; snprintf(s, sizeof(s), "rule%d.example", i); apps_customRemove(s); }
}

static void testIpMemory() {
    apps_cacheClear();
    uint32_t yt = ip4(142, 250, 180, 14), other = ip4(8, 8, 4, 4);
    CHECK(apps_lookupIp(yt, 100) == APP_OTHER);
    apps_cachePut(yt, APP_YOUTUBE, 100);
    CHECK(apps_lookupIp(yt, 100) == APP_YOUTUBE);
    CHECK(apps_lookupIp(other, 100) == APP_OTHER);
    apps_cachePut(yt, APP_GOOGLE, 102);                        // generic must not steal a fresh specific address
    CHECK(apps_lookupIp(yt, 102) == APP_YOUTUBE);
    apps_cachePut(yt, APP_GOOGLE, 120);                        // ...but may once the entry is old
    CHECK(apps_lookupIp(yt, 120) == APP_GOOGLE);
    apps_cachePut(yt, APP_TIKTOK, 121);                        // a specific app always wins
    CHECK(apps_lookupIp(yt, 121) == APP_TIKTOK);
    CHECK(apps_lookupIp(yt, 121 + 361) == APP_OTHER);          // expired after 6 hours
    apps_cachePut(0, APP_YOUTUBE, 1);
    CHECK(apps_lookupIp(0, 1) == APP_OTHER);
    // Telegram: fixed ranges, no DNS needed.
    CHECK(apps_lookupIp(ip4(149, 154, 167, 51), 1) == APP_TELEGRAM);
    CHECK(apps_lookupIp(ip4(149, 154, 175, 100), 1) == APP_TELEGRAM);   // end of the /20
    CHECK(apps_lookupIp(ip4(149, 154, 176, 1), 1) == APP_OTHER);        // just outside
    CHECK(apps_lookupIp(ip4(91, 108, 4, 10), 1) == APP_TELEGRAM);
    CHECK(apps_lookupIp(ip4(91, 108, 7, 255), 1) == APP_TELEGRAM);
    CHECK(apps_lookupIp(ip4(91, 108, 24, 1), 1) == APP_OTHER);
    CHECK(apps_lookupIp(ip4(185, 76, 151, 9), 1) == APP_TELEGRAM);
    // Many addresses, 2-way sets: the table must never return a wrong app for an address it holds.
    apps_cacheClear();
    int wrong = 0;
    for (int i = 0; i < 400; i++) apps_cachePut(ip4(10, i / 250, i % 250, 7), (i % 2) ? APP_NETFLIX : APP_SPOTIFY, 5);
    for (int i = 0; i < 400; i++) {
        uint8_t a = apps_lookupIp(ip4(10, i / 250, i % 250, 7), 5);
        if (a != APP_OTHER && a != ((i % 2) ? APP_NETFLIX : APP_SPOTIFY)) wrong++;
    }
    CHECK(wrong == 0);
}

static void testDnsParse() {
    char name[96];
    auto q = makeQuery("WWW.Example.COM");
    CHECK(dns_parseQName(q.data(), (int)q.size(), name, sizeof(name)) && strcmp(name, "www.example.com") == 0);
    CHECK(!dns_parseQName(q.data(), 5, name, sizeof(name)));
    uint8_t junk[40]; memset(junk, 0x3F, sizeof(junk));         // label length 63 runs past the packet
    char tiny[8];
    CHECK(!dns_parseQName(junk, sizeof(junk), tiny, sizeof(tiny)) || tiny[0] != '\0');

    DnsLearn L;
    auto r1 = makeReply("www.youtube.com", {}, {ip4(142, 250, 180, 14), ip4(142, 250, 180, 46)});
    CHECK(dns_learnFromReply(r1.data(), (int)r1.size(), apps_classifyDomain("www.youtube.com"), L));
    CHECK(L.app == APP_YOUTUBE && L.nIps == 2 && L.ips[0] == ip4(142, 250, 180, 14) && L.ips[1] == ip4(142, 250, 180, 46));

    // The question is unknown but the CNAME chain reveals the app.
    auto r2 = makeReply("video.example.net", {"rr1---sn-abc.googlevideo.com"}, {ip4(172, 217, 1, 1)});
    CHECK(dns_learnFromReply(r2.data(), (int)r2.size(), APP_OTHER, L));
    CHECK(L.app == APP_YOUTUBE && L.nIps == 1);

    // A known question name is not overridden by a CNAME.
    auto r3 = makeReply("www.facebook.com", {"star.c10r.facebook.com"}, {ip4(157, 240, 1, 35)});
    CHECK(dns_learnFromReply(r3.data(), (int)r3.size(), APP_FACEBOOK, L) && L.app == APP_FACEBOOK);

    auto r4 = makeReply("nothing.example", {}, {ip4(1, 2, 3, 4)});
    CHECK(dns_learnFromReply(r4.data(), (int)r4.size(), APP_OTHER, L) && L.app == APP_OTHER && L.nIps == 1);

    // Not a reply, an error reply, and truncated packets must be rejected without reading past the end.
    auto bad = r1; bad[2] &= 0x7F;
    CHECK(!dns_learnFromReply(bad.data(), (int)bad.size(), APP_OTHER, L));
    auto nx = r1; nx[3] |= 3;
    CHECK(!dns_learnFromReply(nx.data(), (int)nx.size(), APP_OTHER, L));
    for (size_t cut = 0; cut < r2.size(); cut++) dns_learnFromReply(r2.data(), (int)cut, APP_OTHER, L);   // must not crash (run under -fsanitize in CI)
    CHECK(true);
    // Compression-pointer loop
    std::vector<uint8_t> loop = {0, 1, 0x81, 0x80, 0, 0, 0, 1, 0, 0, 0, 0, 0xC0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 2, 0xC0, 12};
    dns_learnFromReply(loop.data(), (int)loop.size(), APP_OTHER, L);
    CHECK(true);
    // More than 8 A records: only 8 kept
    std::vector<uint32_t> many; for (int i = 0; i < 12; i++) many.push_back(ip4(9, 9, 9, i + 1));
    auto r5 = makeReply("many.example", {}, many);
    CHECK(dns_learnFromReply(r5.data(), (int)r5.size(), APP_OTHER, L) && L.nIps == 8);
}

// Offer traffic much faster than the limit and check how much gets through.
static uint64_t shape(uint32_t kbps, int seconds, int offeredMbps, int pkt) {
    Bucket b = {};
    uint32_t rate = kbps * 125u;
    uint64_t passed = 0, now = 1000000;
    uint64_t gapUs = (uint64_t)pkt * 8 * 1000000 / ((uint64_t)offeredMbps * 1000000);
    for (uint64_t t = 0; t < (uint64_t)seconds * 1000000; t += gapUs) {
        now += gapUs;
        bucket_refill(b, rate, now);
        if (bucket_has(b, pkt)) { bucket_take(b, pkt); passed += pkt; }
    }
    return passed;
}

static void testShaper() {
    struct { uint32_t kbps; int offered; } cases[] = { {1000, 20}, {5000, 50}, {256, 10}, {20000, 100} };
    for (auto &c : cases) {
        uint64_t passed = shape(c.kbps, 10, c.offered, 1400);
        double expect = (double)c.kbps * 125 * 10 + bucket_burst(c.kbps * 125u);   // rate x time + one burst
        double err = ((double)passed - expect) / expect;
        printf("  limit %6u kbps offered %3d Mbit/s: passed %.2f Mbit/s (%.1f%% off the ideal)\n",
               c.kbps, c.offered, passed * 8.0 / 10 / 1e6, err * 100);
        CHECK(err > -0.06 && err < 0.06);
    }
    // Under the limit nothing is dropped.
    CHECK(shape(10000, 5, 2, 1400) >= (uint64_t)(2e6 / 8 * 5 * 0.99));
    // A long pause refills the bucket, but never beyond the burst.
    Bucket b = {}; bucket_refill(b, 125000, 0); bucket_take(b, b.tokens);
    bucket_refill(b, 125000, 3600ULL * 1000000ULL);
    CHECK(b.tokens == bucket_burst(125000));
    CHECK(bucket_burst(1000) == 8192 && bucket_burst(4000000) == 1000000);
}


static void testSeenOnPhones() {
    // names from a real Oppo/Realme phone that used to land in "Other"
    CHECK_APP("icosa-service-sg.allawnos.com", APP_PHONEUPDATE);
    CHECK_APP("mdp-appconf-eg.heytapdl.com", APP_PHONEUPDATE);
    CHECK_APP("uc-track-gl.heytapmobi.com", APP_PHONEUPDATE);
    CHECK_APP("sgepodownload.mediatek.com", APP_PHONEUPDATE);
    CHECK_APP("2.android.pool.ntp.org", APP_SYSTEM);
    CHECK_APP("pool.ntp.org", APP_SYSTEM);
    CHECK_APP("time.android.com", APP_SYSTEM);
    CHECK_APP("connectivitycheck.gstatic.com", APP_SYSTEM);
    CHECK_APP("www.gstatic.com", APP_GOOGLE);
    CHECK_APP("ohttp-relay-safebrowsing-android.google.fastly-edge.com", APP_GOOGLE);
    CHECK_APP("www.google.us", APP_GOOGLE);
    CHECK_APP("tags.tiqcdn.com", APP_ADS);
    CHECK_APP("beacon.taboola.com", APP_ADS);
    // shared CDN addresses are never remembered, so they cannot be credited to the wrong app
    apps_cacheClear();
    apps_cachePut(ip4(104, 18, 5, 5), APP_AI, 10);              // Cloudflare
    apps_cachePut(ip4(151, 101, 1, 1), APP_OTHERMUSIC, 10);     // Fastly
    CHECK(apps_lookupIp(ip4(104, 18, 5, 5), 10) == APP_OTHER);
    CHECK(apps_lookupIp(ip4(151, 101, 1, 1), 10) == APP_OTHER);
    apps_cachePut(ip4(31, 13, 70, 1), APP_FACEBOOK, 10);        // not shared
    CHECK(apps_lookupIp(ip4(31, 13, 70, 1), 10) == APP_FACEBOOK);
    CHECK(apps_lookupIp(ip4(149, 154, 167, 50), 10) == APP_TELEGRAM);   // fixed ranges still work
}

static void testBaseDomain() {
    char b[64];
    dns_baseDomain("rr3---sn-p5qlsn7e.googlevideo.com", b, sizeof(b)); CHECK(strcmp(b, "googlevideo.com") == 0);
    dns_baseDomain("www.example.co.uk", b, sizeof(b));               CHECK(strcmp(b, "example.co.uk") == 0);
    dns_baseDomain("a.b.example.com.eg", b, sizeof(b));              CHECK(strcmp(b, "example.com.eg") == 0);
    dns_baseDomain("example.com", b, sizeof(b));                     CHECK(strcmp(b, "example.com") == 0);
    dns_baseDomain("graph.facebook.com", b, sizeof(b));              CHECK(strcmp(b, "facebook.com") == 0);
    dns_baseDomain("localhost", b, sizeof(b));                       CHECK(strcmp(b, "localhost") == 0);
    dns_baseDomain("co.uk", b, sizeof(b));                           CHECK(strcmp(b, "co.uk") == 0);
    dns_baseDomain("a.google.us", b, sizeof(b));                     CHECK(strcmp(b, "google.us") == 0);
    char tiny[6];
    dns_baseDomain("www.example.com", tiny, sizeof(tiny));           CHECK(strlen(tiny) <= 5);
}

static void testNotice() {
    CHECK(dns_isConnectivityCheck("connectivitycheck.gstatic.com"));
    CHECK(dns_isConnectivityCheck("captive.apple.com"));
    CHECK(dns_isConnectivityCheck("www.msftconnecttest.com"));
    CHECK(!dns_isConnectivityCheck("www.gstatic.com"));
    CHECK(!dns_isConnectivityCheck("notcaptive.apple.com.evil.com"));
    CHECK(!dns_isConnectivityCheck("xcaptive.apple.com"));
    std::vector<uint8_t> q = makeQuery("connectivitycheck.gstatic.com");
    uint8_t out[512];
    const uint8_t ap[4] = {192, 168, 4, 1};
    int n = dns_buildAnswerA(q.data(), (int)q.size(), out, sizeof(out), ap, 5);
    CHECK(n == (int)q.size() + 16);
    CHECK(out[7] == 1 && (out[2] & 0x80) && (out[3] & 0x0F) == 0);
    CHECK(out[n - 4] == 192 && out[n - 3] == 168 && out[n - 2] == 4 && out[n - 1] == 1);
    CHECK(out[n - 10] == 0 && out[n - 9] == 0 && out[n - 8] == 0 && out[n - 7] == 5);      // TTL 5
    CHECK(dns_buildAnswerA(q.data(), (int)q.size(), out, 10, ap, 5) == 0);
}

// ---- ad blocking -------------------------------------------------------------------------
static AdVerdict verdictOf(const char *d, const UserLists &u, bool on = true) {
    return adblock_verdict(d, u, on, BLOCKLIST_DATA, BLOCKLIST_BYTES);
}

static void testBlocklist() {
    UserLists none;
    // every name the generator wrote must be found (this checks the Python encoder against the C++ decoder)
    std::ifstream f("../blocklist/compiled-names.txt");
    std::string line; int total = 0, missing = 0;
    while (std::getline(f, line)) {
        if (line.empty()) continue;
        total++;
        if (!blocklist_contains(BLOCKLIST_DATA, BLOCKLIST_BYTES, adblock_hash64(line.data(), line.size()))) {
            if (missing++ < 5) printf("  missing: %s\n", line.c_str());
        }
    }
    printf("  built-in list: %d names in %zu bytes (%.2f B/name), %d missing\n", total, (size_t)BLOCKLIST_BYTES, (double)BLOCKLIST_BYTES / total, missing);
    CHECK(total > 3000);
    CHECK(missing == 0);
    CHECK(blocklist_count(BLOCKLIST_DATA, BLOCKLIST_BYTES) > 3000);

    // children and known trackers
    CHECK(verdictOf("doubleclick.net", none) == AB_LIST);
    CHECK(verdictOf("ad.doubleclick.net", none) == AB_LIST);
    CHECK(verdictOf("x.y.z.doubleclick.net", none) == AB_LIST);
    CHECK(verdictOf("tags.tiqcdn.com", none) == AB_LIST);
    CHECK(verdictOf("beacon.taboola.com", none) == AB_LIST);
    CHECK(verdictOf("ads.youtube.com", none) == AB_LIST);
    CHECK(verdictOf("doubleclick.net", none, false) == AB_PASS);     // list switched off
    CHECK(verdictOf("notdoubleclick.net", none) == AB_PASS);         // label boundary

    // things that must never be blocked
    const char *safe[] = {"www.google.com","www.googleapis.com","connectivitycheck.gstatic.com","www.youtube.com","rr3---sn.googlevideo.com",
        "graph.facebook.com","www.facebook.com","scontent.xx.fbcdn.net","api.whatsapp.net","mmg.whatsapp.net","www.instagram.com","www.tiktok.com",
        "app.snapchat.com","web.telegram.org","pool.ntp.org","time.android.com","www.netflix.com","open.spotify.com","play.googleapis.com",
        "www.apple.com","www.microsoft.com","download.windowsupdate.com","github.com","raw.githubusercontent.com","www.wikipedia.org","www.reddit.com",
        "discord.com","zoom.us","icosa-service-sg.allawnos.com","sgepodownload.mediatek.com","www.amazon.com"};
    for (const char *d : safe) { checks++; if (verdictOf(d, none) != AB_PASS) { failures++; printf("FAIL blocked a good name: %s\n", d); } }

    // false matches: random names that are not in the list
    std::mt19937 rng(7);
    int fp = 0, tries = 300000;
    for (int i = 0; i < tries; i++) {
        char name[40];
        snprintf(name, sizeof(name), "h%08x.example%u.test", (unsigned)rng(), (unsigned)(rng() % 1000));
        if (blocklist_contains(BLOCKLIST_DATA, BLOCKLIST_BYTES, adblock_hash64(name, strlen(name)))) fp++;
    }
    printf("  false matches: %d of %d (expected about %.2f)\n", fp, tries, tries / 1048576.0);
    CHECK(fp <= 8);

    // damaged data must not crash or match
    uint8_t junk[64] = {'B','L',1, 5, 20, 64, 1,0,0,0, 1,0,0,0, 9,0};
    CHECK(!blocklist_contains(junk, sizeof(junk), 12345));
    CHECK(!blocklist_contains(BLOCKLIST_DATA, 10, 12345));
    CHECK(!blocklist_contains(BLOCKLIST_DATA, 200, adblock_hash64("zzzz.invalid", 12)));
}

static void testHosts() {
    const char *text =
        "# my list\n"
        "0.0.0.0 ads.example.com\n"
        "127.0.0.1   Tracker.Example.NET   other.example.org  # two names\n"
        "bare.example.com\n"
        "||adblock.example.com^\n"
        "@@good.ads.example.com\n"
        "@@||fine.example.com^\n"
        "! adblock comment\n"
        "0.0.0.0 localhost\n"
        "1.2.3.4\n"
        "not a host!!\n"
        "\n";
    UserLists u; HostsStats st;
    CHECK(hosts_parse(text, strlen(text), u, st));
    printf("  hosts: %u block, %u allow, %u ignored\n", st.blocks, st.allows, st.ignored);
    CHECK(st.blocks == 5);            // ads, tracker, other, bare, adblock
    CHECK(st.allows == 2);
    CHECK(st.ignored >= 2);
    CHECK(verdictOf("ads.example.com", u) == AB_USER);
    CHECK(verdictOf("deep.sub.ads.example.com", u) == AB_USER);        // children follow the parent
    CHECK(verdictOf("tracker.example.net", u) == AB_USER);             // case folded
    CHECK(verdictOf("other.example.org", u) == AB_USER);
    CHECK(verdictOf("bare.example.com", u) == AB_USER);
    CHECK(verdictOf("adblock.example.com", u) == AB_USER);
    CHECK(verdictOf("good.ads.example.com", u) == AB_PASS);            // allow beats the parent's block
    CHECK(verdictOf("x.good.ads.example.com", u) == AB_PASS);
    CHECK(verdictOf("fine.example.com", u) == AB_PASS);
    CHECK(verdictOf("example.com", u) == AB_PASS);
    CHECK(verdictOf("localhost", u) == AB_PASS);
    // allow also beats the built-in list
    const char *al = "@@doubleclick.net\n";
    UserLists u2; HostsStats st2;
    CHECK(hosts_parse(al, strlen(al), u2, st2));
    CHECK(verdictOf("ad.doubleclick.net", u2) == AB_PASS);
    hosts_free(u2);
    hosts_free(u);

    // the caps
    std::string big;
    for (int i = 0; i < MAX_USER_BLOCKS + 50; i++) big += "0.0.0.0 host" + std::to_string(i) + ".example.com\n";
    CHECK(hosts_parse(big.c_str(), big.size(), u, st));
    CHECK(st.blocks == MAX_USER_BLOCKS && st.full);
    hosts_free(u);
    CHECK(hosts_parse("", 0, u, st) && st.blocks == 0);
    hosts_free(u);
}

static void testSetRule() {
    char out[512];
    const char *t = "# mine\n0.0.0.0 a.example.com\n@@b.example.com\n";
    size_t n = hosts_setRule(t, strlen(t), "c.example.com", 'b', out, sizeof(out));
    CHECK(n > 0 && strstr(out, "0.0.0.0 c.example.com\n") && strstr(out, "# mine") && strstr(out, "a.example.com"));
    char tiny[4];
    CHECK(hosts_setRule(out, strlen(out), "a.example.com", 'a', tiny, sizeof(tiny)) == 0);   // does not fit
    char o2[512];
    n = hosts_setRule(t, strlen(t), "a.example.com", 'a', o2, sizeof(o2));      // block -> allow
    CHECK(n > 0 && !strstr(o2, "0.0.0.0 a.example.com") && strstr(o2, "@@a.example.com"));
    n = hosts_setRule(t, strlen(t), "b.example.com", 'r', o2, sizeof(o2));      // remove
    CHECK(n > 0 && !strstr(o2, "b.example.com") && strstr(o2, "a.example.com"));
    n = hosts_setRule("", 0, "z.example.com", 'b', o2, sizeof(o2));
    CHECK(n > 0 && strcmp(o2, "0.0.0.0 z.example.com\n") == 0);
    n = hosts_setRule("no-newline.example.com", 22, "q.example.com", 'b', o2, sizeof(o2));
    CHECK(strcmp(o2, "no-newline.example.com\n0.0.0.0 q.example.com\n") == 0);
    // setting the same rule twice keeps one line
    char o3[512];
    hosts_setRule(o2, strlen(o2), "q.example.com", 'b', o3, sizeof(o3));
    CHECK(std::string(o3).find("q.example.com") == std::string(o3).rfind("q.example.com"));
    CHECK(adblock_validHost("a-b.example.com") && !adblock_validHost("nodots") && !adblock_validHost("a..b.com") && !adblock_validHost("bad name.com") && !adblock_validHost(".x.com"));
}

static void testBlockedReply() {
    std::vector<uint8_t> q = makeQuery("ads.example.com");
    uint8_t out[512];
    int n = dns_buildBlocked(q.data(), (int)q.size(), out, sizeof(out));
    CHECK(n == (int)q.size() + 16);
    CHECK(out[0] == q[0] && out[1] == q[1]);
    CHECK((out[2] & 0x80) && (out[3] & 0x0F) == 0);                    // response, NOERROR
    CHECK(out[7] == 1);                                                // one answer
    CHECK(out[n - 6] == 0x00 && out[n - 5] == 0x04);                   // rdlength 4
    CHECK(out[n - 4] == 0 && out[n - 3] == 0 && out[n - 2] == 0 && out[n - 1] == 0);   // 0.0.0.0
    // AAAA -> no data
    std::vector<uint8_t> q6 = q; q6[q6.size() - 3] = 28;
    n = dns_buildBlocked(q6.data(), (int)q6.size(), out, sizeof(out));
    CHECK(n == (int)q6.size() && out[7] == 0 && (out[3] & 0x0F) == 0);
    // not a query / several questions / garbage
    std::vector<uint8_t> r = q; r[2] |= 0x80;
    CHECK(dns_buildBlocked(r.data(), (int)r.size(), out, sizeof(out)) == 0);
    std::vector<uint8_t> two = q; two[5] = 2;
    CHECK(dns_buildBlocked(two.data(), (int)two.size(), out, sizeof(out)) == 0);
    CHECK(dns_buildBlocked(q.data(), 10, out, sizeof(out)) == 0);
    CHECK(dns_buildBlocked(q.data(), (int)q.size(), out, 20) == 0);
}


// ---- storage ring: a RAM "flash" that can lose power at any byte ----
struct RamFlash {
    std::vector<uint8_t> mem;
    long budget = -1;                       // bytes that may still be written before "power is cut"; -1 = no cut
    bool failErase = false;
    explicit RamFlash(size_t sectors) : mem(sectors * RING_SECTOR, 0xFF) {}
};
static bool rfRead(void *c, uint32_t off, void *dst, size_t len) {
    RamFlash *f = (RamFlash *)c; if (off + len > f->mem.size()) return false;
    memcpy(dst, f->mem.data() + off, len); return true;
}
static bool rfWrite(void *c, uint32_t off, const void *src, size_t len) {
    RamFlash *f = (RamFlash *)c; if (off + len > f->mem.size()) return false;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < len; i++) {
        if (f->budget == 0) return false;                       // power cut in the middle of the write
        if (f->budget > 0) f->budget--;
        f->mem[off + i] &= s[i];                                // real flash can only clear bits
    }
    return true;
}
static bool rfErase(void *c, uint32_t off, size_t len) {
    RamFlash *f = (RamFlash *)c;
    if (f->failErase || off % RING_SECTOR || len != RING_SECTOR || off + len > f->mem.size()) return false;
    if (f->budget == 0) return false;
    memset(f->mem.data() + off, 0xFF, len); return true;
}
static std::vector<uint8_t> blobOf(int n, int len) {
    std::vector<uint8_t> v(len);
    for (int i = 0; i < len; i++) v[i] = (uint8_t)(n * 31 + i * 7);
    return v;
}
static void testRing() {
    RingStream s = {2, 2, 5, RING_MAGIC};                     // 5 slots of 2 sectors starting at sector 2
    RamFlash fl(16);
    FlashOps ops = {&fl, rfRead, rfWrite, rfErase};
    RingState st = {};
    uint8_t buf[8192]; size_t got = 0;

    CHECK(!ring_read(ops, s, st, buf, sizeof(buf), got));                // empty ring
    for (int n = 1; n <= 23; n++) {                                      // 23 saves wrap the 5-slot ring several times
        auto b = blobOf(n, 1000 + n * 13);                               // odd lengths: tail padding
        CHECK(ring_write(ops, s, st, b.data(), b.size()));
        RingState fresh = {};                                            // a "reboot": nothing remembered
        CHECK(ring_read(ops, s, fresh, buf, sizeof(buf), got));
        CHECK(got == b.size() && memcmp(buf, b.data(), got) == 0);
    }
    RingState fresh = {};
    auto last = blobOf(23, 1000 + 23 * 13);
    CHECK(ring_read(ops, s, fresh, buf, sizeof(buf), got) && got == last.size());
    auto nxt = blobOf(24, 500);
    CHECK(ring_write(ops, s, fresh, nxt.data(), nxt.size()));            // numbering continues after a reboot
    RingState again = {};
    CHECK(ring_read(ops, s, again, buf, sizeof(buf), got) && got == nxt.size() && memcmp(buf, nxt.data(), got) == 0);

    std::vector<uint8_t> huge(ring_capacity(s) + 1, 1);
    CHECK(!ring_write(ops, s, again, huge.data(), huge.size()));         // too big is refused, not truncated
    CHECK(ring_read(ops, s, again, buf, sizeof(buf), got) && got == nxt.size());

    // Corrupt the newest slot: the previous snapshot is used instead.
    RingState c = {};
    ring_scan(ops, s, c);
    fl.mem[ring_slotOff(s, c.lastSlot) + sizeof(RingHdr) + 3] ^= 0x55;
    RingState after = {};
    auto prev = blobOf(23, 1000 + 23 * 13);
    CHECK(ring_read(ops, s, after, buf, sizeof(buf), got) && got == prev.size() && memcmp(buf, prev.data(), got) == 0);

    // A cut at EVERY byte of a save must leave either the old or the new snapshot, never garbage.
    for (long cut = 0; cut < 2300; cut += 7) {
        RamFlash f2(16);
        FlashOps o2 = {&f2, rfRead, rfWrite, rfErase};
        RingState a = {};
        auto oldB = blobOf(1, 1500), newB = blobOf(2, 1777);
        CHECK(ring_write(o2, s, a, oldB.data(), oldB.size()));
        f2.budget = cut;
        bool ok = ring_write(o2, s, a, newB.data(), newB.size());
        f2.budget = -1;
        RingState r = {};
        bool rd = ring_read(o2, s, r, buf, sizeof(buf), got);
        CHECK(rd);
        if (rd) {
            bool isOld = got == oldB.size() && memcmp(buf, oldB.data(), got) == 0;
            bool isNew = got == newB.size() && memcmp(buf, newB.data(), got) == 0;
            CHECK(isOld || isNew);
            if (ok) CHECK(isNew);
        }
        auto again2 = blobOf(3, 900);                                     // and the ring keeps working afterwards
        CHECK(ring_write(o2, s, r, again2.data(), again2.size()));
        RingState r2 = {};
        CHECK(ring_read(o2, s, r2, buf, sizeof(buf), got) && got == again2.size() && memcmp(buf, again2.data(), got) == 0);
    }

    // A sector that refuses to erase: the save fails, the old snapshot survives.
    RamFlash f3(16); FlashOps o3 = {&f3, rfRead, rfWrite, rfErase};
    RingState e = {}; auto b1 = blobOf(5, 700), b2 = blobOf(6, 800);
    CHECK(ring_write(o3, s, e, b1.data(), b1.size()));
    f3.failErase = true;
    CHECK(!ring_write(o3, s, e, b2.data(), b2.size()));
    f3.failErase = false;
    RingState e2 = {};
    CHECK(ring_read(o3, s, e2, buf, sizeof(buf), got) && got == b1.size() && memcmp(buf, b1.data(), got) == 0);
}

// ---- usage log: wraps, survives reboots and power cuts ----
struct CountCtx { uint32_t minSeq = 0xFFFFFFFFu, maxSeq = 0; int n = 0; bool bad = false; };
static void countCb(void *c, const uint8_t *payload, uint32_t seq) {
    CountCtx *x = (CountCtx *)c; x->n++;
    if (seq < x->minSeq) x->minSeq = seq;
    if (seq > x->maxSeq) x->maxSeq = seq;
    uint32_t v; memcpy(&v, payload, 4);
    if (v != seq * 7u) x->bad = true;                       // payload belongs to its sequence number
}
static void testLog() {
    LogCfg c = {1, 4, 96};                                   // 4 sectors x 42 records
    RamFlash fl(8);
    FlashOps ops = {&fl, rfRead, rfWrite, rfErase};
    LogState st = {};
    uint8_t pay[88]; memset(pay, 0, sizeof(pay));
    uint32_t n = 0;
    for (int i = 0; i < 500; i++) {                         // wraps the 168-record log about 3 times
        n++; uint32_t v = n * 7u; memcpy(pay, &v, 4);
        CHECK(log_append(ops, c, st, pay, sizeof(pay)));
        if (i % 97 == 0) { LogState re = {}; log_scan(ops, c, re); CHECK(re.seq == n); st = re; }   // a "reboot"
    }
    CountCtx x; log_foreach(ops, c, countCb, &x);
    CHECK(!x.bad && x.maxSeq == n && x.n >= 126 && x.n <= 168 && x.maxSeq - x.minSeq + 1 == (uint32_t)x.n);

    // power cut at many points while appending across sector boundaries
    for (long cut = 0; cut < 400; cut += 3) {
        RamFlash f2(8); FlashOps o2 = {&f2, rfRead, rfWrite, rfErase};
        LogState a = {}; uint32_t k = 0;
        for (int i = 0; i < 41; i++) { k++; uint32_t v = k * 7u; memcpy(pay, &v, 4); CHECK(log_append(o2, c, a, pay, sizeof(pay))); }
        f2.budget = cut;
        uint32_t v = (a.seq + 1) * 7u; memcpy(pay, &v, 4);
        bool ok = log_append(o2, c, a, pay, sizeof(pay));   // this one crosses into the next sector
        f2.budget = -1;
        LogState re = {}; log_scan(o2, c, re);
        CountCtx y; log_foreach(o2, c, countCb, &y);
        CHECK(!y.bad && y.n >= 41 && y.n <= 42 && (!ok || y.n == 42));
        for (int i = 0; i < 100; i++) { uint32_t w = (re.seq + 1) * 7u; memcpy(pay, &w, 4); log_append(o2, c, re, pay, sizeof(pay)); }
        CountCtx z; log_foreach(o2, c, countCb, &z);
        CHECK(!z.bad && z.n > 100 && z.maxSeq > y.maxSeq);   // and the log keeps working
    }
}

// ---- history: slices, range, monthly plan ----
static void testHistory() {
    uint8_t buf[SLICE_BYTES]; uint8_t u[3] = {3, 7, 9}; uint32_t b[3] = {1000, 2000, 4000000000u};
    slice_pack(buf, 12345, u, b, 3);
    uint32_t ts; uint8_t uo[SLICE_MAX]; uint32_t bo[SLICE_MAX];
    CHECK(slice_unpack(buf, ts, uo, bo) == 3 && ts == 12345 && uo[1] == 7 && bo[2] == 4000000000u);

    RangeAcc r; range_init(r, 3000, 3000 + 3600, -1);        // one hour = 12 slices
    for (int i = 0; i < 12; i++) {
        uint32_t t5 = 3000 / 300 + i; uint8_t us[2] = {1, 2}; uint32_t by[2] = {100, 50};
        slice_pack(buf, t5, us, by, 2); range_add(r, buf);
    }
    slice_pack(buf, 3000 / 300 + 40, u, b, 1); range_add(r, buf);          // outside the range: ignored
    CHECK(r.total == 1800 && r.nUsers == 2 && r.slices == 12 && r.step == 300 && r.buckets == 12);
    CHECK(r.series[0] == 150 && r.series[11] == 150);
    double mbps = range_avgMbps(r);
    CHECK(mbps > 0.0000039 && mbps < 0.0000041);                            // 1800 B * 8 / 3600 s = 4 bit/s
    RangeAcc one; range_init(one, 3000, 6600, 2);
    for (int i = 0; i < 12; i++) { uint8_t us[2] = {1, 2}; uint32_t by[2] = {100, 50}; slice_pack(buf, 10 + i, us, by, 2); range_add(one, buf); }
    CHECK(one.total == 600 && one.nUsers == 1 && one.user[0] == 2);
    RangeAcc big; range_init(big, 0, 7 * 86400, -1);                        // a week -> 96 buckets of 2 h
    CHECK(big.buckets <= RANGE_BUCKETS && big.step % 300 == 0 && big.step * big.buckets >= 7 * 86400);

    CHECK(plan_cycleIndex(2026, 3, 10, 1) == 2026 * 12 + 2);
    CHECK(plan_cycleIndex(2026, 3, 10, 15) == 2026 * 12 + 1);               // before the reset day: still the old cycle
    CHECK(plan_cycleIndex(2026, 1, 3, 20) == 2025 * 12 + 11);               // across the new year
    PlanState* p = new PlanState; plan_defaults(*p);
    CHECK(!plan_advance(*p, 2026, 3, 10) && p->cycleIdx == plan_cycleIndex(2026, 3, 10, 1));
    DayEntry *d = new DayEntry[2]; memset(d, 0, 2 * sizeof(DayEntry));
    d[0].user = 4; d[0].kb = 1000; d[0].appKB[5] = 600; d[0].appKB[9] = 300;
    d[1].user = 6; d[1].kb = 50;
    plan_addDay(*p, d, 2); plan_addDay(*p, d, 2);
    CHECK(p->cycleN == 2 && p->cycleKB[0] == 2000 && p->cycleAppKB[0][5] == 1200);
    CHECK(!plan_advance(*p, 2026, 3, 31) && p->nDigests == 0);              // same cycle
    CHECK(plan_advance(*p, 2026, 4, 1) && p->nDigests == 1 && p->cycleN == 0);   // a new month closes it
    const MonthDigest &md = p->digests[0];
    CHECK(md.totalKB == 2100 && md.n == 2 && md.u[0].user == 4 && md.u[0].topApp == 5 && md.u[0].topKB == 1200);
    CHECK(md.u[1].topApp == 0xFF && md.capGB == 150);
    CHECK(plan_advance(*p, 2026, 5, 20) && p->nDigests == 2);               // a board that was off on the 1st still rolls over
    for (int m = 6; m < 6 + 20; m++) plan_advance(*p, 2026 + (m - 1) / 12, ((m - 1) % 12) + 1, 1);
    CHECK(p->nDigests == PLAN_MONTHS);                                      // only the newest 12 months are kept
    CHECK(p->digests[PLAN_MONTHS - 1].cycleIdx > p->digests[0].cycleIdx);
    p->cfg.autoRollover = 0;
    int before = p->nDigests;
    CHECK(!plan_advance(*p, 2030, 1, 1) && p->nDigests == before);          // switched off: never closes by itself
    delete[] d; delete p;
}

// ---- channel scoring ----
static void testChannels() {
    ChanResult r;
    ChanAP crowded[] = {{6, -45}, {6, -50}, {6, -60}, {7, -55}, {5, -65}, {1, -85}, {11, -80}};
    chan_score(crowded, 7, r);
    CHECK(r.aps[6] == 3 && r.aps[7] == 1 && r.aps[1] == 1);
    CHECK(r.score[6] > r.score[1] && r.score[6] > r.score[11]);
    CHECK(r.score[7] > r.score[11] && r.score[4] > r.score[13]);           // neighbours of the busy channel are noisy too
    CHECK(r.bestClear == 1 || r.bestClear == 11);                          // never 6
    CHECK(chan_shouldMove(r, 6) && !chan_shouldMove(r, 1));
    ChanAP quiet[] = {{6, -90}};
    chan_score(quiet, 1, r);
    CHECK(!chan_shouldMove(r, 6));                                         // a far-away network is not worth moving for
    chan_score(nullptr, 0, r);
    CHECK(r.score[6] == 0 && r.best == 1 && !chan_shouldMove(r, 6));
    ChanAP odd[] = {{0, -40}, {14, -40}, {200, -40}};
    chan_score(odd, 3, r);                                                 // channels outside 1-13 are ignored, not crashed on
    CHECK(r.score[6] == 0);
    CHECK(!chan_shouldMove(r, 0) && !chan_shouldMove(r, 99));
}

// ---- DNS cache ----
static int mkQuery(uint8_t *q, const char *name, int qtype, uint16_t id, bool edns) {
    memset(q, 0, 64);
    q[0] = id >> 8; q[1] = id; q[2] = 0x01; q[5] = 1; q[11] = edns ? 1 : 0;
    int o = 12;
    const char *p = name;
    while (*p) { const char *d = strchr(p, '.'); int l = d ? (int)(d - p) : (int)strlen(p); q[o++] = l; memcpy(q + o, p, l); o += l; p += l; if (d) p++; }
    q[o++] = 0; q[o++] = qtype >> 8; q[o++] = qtype; q[o++] = 0; q[o++] = 1;
    return o;
}
static int mkReply(uint8_t *r, const uint8_t *q, int qlen, uint32_t ttl, int rcode, bool tc, int answers) {
    memcpy(r, q, qlen);
    r[2] = 0x81 | (tc ? 0x02 : 0); r[3] = 0x80 | rcode; r[7] = answers; r[11] = 0;
    int o = qlen;
    for (int i = 0; i < answers; i++) {
        r[o++] = 0xC0; r[o++] = 0x0C; r[o++] = 0; r[o++] = 1; r[o++] = 0; r[o++] = 1;
        r[o++] = ttl >> 24; r[o++] = ttl >> 16; r[o++] = ttl >> 8; r[o++] = ttl; r[o++] = 0; r[o++] = 4;
        r[o++] = 93; r[o++] = 184; r[o++] = 216; r[o++] = 34;
    }
    return o;
}
static void testDnsCache() {
    static DnsCache c; memset(&c, 0, sizeof(c));
    uint8_t q[64], q2[64], r[400], out[400];
    int ql = mkQuery(q, "Example.COM", 1, 0x1234, false), ql2 = mkQuery(q2, "example.com", 1, 0xBEEF, false);
    uint64_t k1, k2, k3, k4;
    CHECK(dnsc_makeKey(q, ql, k1) && dnsc_makeKey(q2, ql2, k2) && k1 == k2);                 // case-insensitive
    uint8_t q3[64]; int ql3 = mkQuery(q3, "example.com", 28, 1, false);
    CHECK(dnsc_makeKey(q3, ql3, k3) && k3 != k1);                                            // AAAA is another question
    uint8_t q4[64]; int ql4 = mkQuery(q4, "example.com", 1, 1, true);
    CHECK(dnsc_makeKey(q4, ql4, k4) && k4 != k1);                                            // EDNS changes the key
    uint8_t tiny[8] = {0};
    CHECK(!dnsc_makeKey(q, 10, k4) && !dnsc_makeKey(tiny, 5, k4));                           // too short: no key written

    int rl = mkReply(r, q, ql, 300, 0, false, 1);
    CHECK(dnsc_get(c, k1, q2, out, sizeof(out), 1000) == 0 && c.misses == 1);
    dnsc_put(c, k1, r, rl, 1000);
    int gl = dnsc_get(c, k1, q2, out, sizeof(out), 1000 + 100 * 1000);
    CHECK(gl == rl && out[0] == 0xBE && out[1] == 0xEF);                                     // the asker's own id
    uint32_t ttl = dnsc_rd32(out + ql + 6);
    CHECK(ttl == 200);                                                                       // counted down by the 100 s it sat in the cache
    CHECK(dnsc_get(c, k1, q2, out, sizeof(out), 1000 + 301 * 1000) == 0);                    // expired
    CHECK(c.hits == 1);

    memset(&c, 0, sizeof(c));
    rl = mkReply(r, q, ql, 300, 3, false, 0);
    dnsc_put(c, k1, r, rl, 0);                                                                // NXDOMAIN
    CHECK(dnsc_get(c, k1, q, out, sizeof(out), 1) == 0);
    rl = mkReply(r, q, ql, 300, 0, true, 1);
    dnsc_put(c, k1, r, rl, 0);                                                                // truncated
    CHECK(dnsc_get(c, k1, q, out, sizeof(out), 1) == 0);
    rl = mkReply(r, q, ql, 5, 0, false, 1);
    dnsc_put(c, k1, r, rl, 0);                                                                // TTL below 20 s
    CHECK(dnsc_get(c, k1, q, out, sizeof(out), 1) == 0);
    rl = mkReply(r, q, ql, 300, 0, false, 1);
    dnsc_put(c, k1, r, rl - 3, 0);                                                            // cut short: does not parse
    CHECK(dnsc_get(c, k1, q, out, sizeof(out), 1) == 0);
    rl = mkReply(r, q, ql, 99999, 0, false, 1);
    dnsc_put(c, k1, r, rl, 0);
    CHECK(dnsc_get(c, k1, q, out, sizeof(out), 599 * 1000) > 0 && dnsc_get(c, k1, q, out, sizeof(out), 601 * 1000) == 0);   // capped at 10 minutes
    dnsc_flush(c);
    CHECK(dnsc_get(c, k1, q, out, sizeof(out), 2) == 0);

    memset(&c, 0, sizeof(c));                                                                 // full cache: the oldest goes
    uint64_t keys[DNSC_ENTRIES + 1];
    for (int i = 0; i <= DNSC_ENTRIES; i++) {
        char nm[32]; snprintf(nm, sizeof(nm), "host%d.example.org", i);
        uint8_t qq[64]; int l = mkQuery(qq, nm, 1, 1, false);
        dnsc_makeKey(qq, l, keys[i]);
        int rr = mkReply(r, qq, l, 300, 0, false, 1);
        dnsc_put(c, keys[i], r, rr, 100 + i);
    }
    CHECK(dnsc_get(c, keys[0], q, out, sizeof(out), 200) == 0 && dnsc_get(c, keys[DNSC_ENTRIES], q, out, sizeof(out), 200) > 0 && dnsc_get(c, keys[1], q, out, sizeof(out), 200) > 0);
    memset(&c, 0, sizeof(c));                                                                 // millis() about to wrap
    rl = mkReply(r, q, ql, 300, 0, false, 1);
    dnsc_put(c, k1, r, rl, 0xFFFFFF00u);
    CHECK(dnsc_get(c, k1, q, out, sizeof(out), 0xFFFFFF00u + 60000u) > 0);
}

// ---- schedules ----
static void testSchedule() {
    Sched s; memset(&s, 0, sizeof(s));
    s.wd = {23 * 60, 7 * 60};                 // school nights: 23:00 - 07:00
    s.we = {1 * 60, 9 * 60};                  // Fri / Sat nights: 01:00 - 09:00
    uint8_t wk = WEEKEND_DEFAULT;             // Friday + Saturday
    // Thursday (4) evening uses the weekday window; the part after midnight runs into Friday (weekend) morning
    CHECK(sched_blocked(s, 4, 23 * 60 + 30, wk));
    CHECK(sched_blocked(s, 5, 0 * 60 + 30, wk));          // Friday 00:30: last night's window
    CHECK(sched_blocked(s, 5, 6 * 60 + 59, wk));
    CHECK(sched_blocked(s, 5, 7 * 60, wk) && !sched_blocked(s, 5, 9 * 60, wk));          // Friday 07:00: yesterday's window is over, today's (01:00-09:00) is running
    CHECK(!sched_blocked(s, 5, 12 * 60, wk));
    CHECK(!sched_blocked(s, 5, 22 * 60, wk));             // Friday evening: the weekend window starts at 01:00, not 22:00
    CHECK(sched_blocked(s, 6, 1 * 60 + 5, wk));           // Saturday 01:05
    CHECK(!sched_blocked(s, 0, 2 * 60, wk));              // Sunday 02:00: Saturday's weekend window ended at 09:00 only if it started at 01:00 that day, not after midnight
    CHECK(!sched_blocked(s, 1, 12 * 60, wk));             // Monday noon
    CHECK(sched_blocked(s, 1, 23 * 60, wk) && sched_blocked(s, 2, 3 * 60, wk));
    Sched none; memset(&none, 0, sizeof(none));
    CHECK(!sched_blocked(none, 3, 0, wk) && !sched_blocked(none, 3, 800, wk));
    Sched same = none; same.wd = {600, 600};
    CHECK(!sched_blocked(same, 2, 600, wk));              // start == end means "no window"
    Sched day = none; day.wd = {8 * 60, 14 * 60};         // a window inside one day
    CHECK(sched_blocked(day, 2, 9 * 60, wk) && !sched_blocked(day, 2, 14 * 60, wk) && !sched_blocked(day, 3, 7 * 60, wk));
    CHECK(sched_valid({0, 1439}) && !sched_valid({0, 1440}));
}

// ---- restart log ----
static void testBootlog() {
    BootLog b; bootlog_init(b);
    CHECK(!bootlog_stamp(b, 1800000000u, 10));            // nothing to stamp
    for (int i = 1; i <= 13; i++) bootlog_push(b, (uint8_t)i);
    CHECK(b.n == BOOTLOG_ENTRIES && b.boots == 13 && b.e[0].reason == 13 && b.e[9].reason == 4);
    CHECK(!bootlog_stamp(b, 5, 1));                        // clock not set yet
    CHECK(bootlog_stamp(b, 1800000100u, 100) && b.e[0].epoch == 1800000000u);
    CHECK(!bootlog_stamp(b, 1800000200u, 200));            // already stamped
    bootlog_push(b, 1);
    CHECK(b.e[0].epoch == 0 && b.e[1].epoch == 1800000000u);
}

// ---- monthly cap ----
static void testCap() {
    CHECK(cap_level(0, 1000) == 0 && cap_level(799, 1000) == 0 && cap_level(800, 1000) == 1 && cap_level(999, 1000) == 1 && cap_level(1000, 1000) == 2);
    CHECK(cap_level(5000, 0) == 0);
    PlanState *p = new PlanState; plan_defaults(*p);
    CHECK(cap_newLevel(*p, 3, 1) && !cap_newLevel(*p, 3, 1) && cap_newLevel(*p, 3, 2) && !cap_newLevel(*p, 3, 1) && !cap_newLevel(*p, 3, 2));
    CHECK(cap_newLevel(*p, 4, 1) && !cap_newLevel(*p, 5, 0));
    CHECK(cap_newTotalLevel(*p, 1) && !cap_newTotalLevel(*p, 1) && cap_newTotalLevel(*p, 2));
    DayEntry d; memset(&d, 0, sizeof(d)); d.user = 3; d.kb = 10;
    plan_advance(*p, 2026, 3, 1); plan_addDay(*p, &d, 1);
    CHECK(plan_advance(*p, 2026, 4, 1));
    CHECK(p->totalWarn == 0 && p->warnLvl[0] == 0 && cap_newLevel(*p, 3, 1));              // a new cycle warns again
    delete p;
}

int main() {
    testClassify();
    testCustomRules();
    testIpMemory();
    testDnsParse();
    testShaper();
    testSeenOnPhones();
    testBaseDomain();
    testNotice();
    testBlocklist();
    testHosts();
    testSetRule();
    testBlockedReply();
    testRing();
    testLog();
    testHistory();
    testChannels();
    testDnsCache();
    testSchedule();
    testBootlog();
    testCap();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
