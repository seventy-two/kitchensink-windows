// Tests for the dashboard's portable code. Build and run with build.bat, or
// on Linux with the command in the README.
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>

#include <cmath>

#include "../src/appindex.h"
#include "../src/cat.h"
#include "../src/gamescan.h"
#include "../src/grab.h"
#include "../src/local.h"
#include "../src/model.h"
#include "../src/netrate.h"
#include "../src/retro.h"
#include "../src/shell.h"
#include "../src/sky.h"
#include "../src/sse.h"
#include "../src/weather_icon.h"
#include "../src/winkey.h"

static int failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                \
        }                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                 \
    do {                                                               \
        auto va = (a);                                                 \
        auto vb = (b);                                                 \
        if (!(va == vb)) {                                             \
            std::printf("%s:%d: CHECK_EQ failed: %s != %s\n", __FILE__, __LINE__, #a, #b); \
            ++failures;                                                \
        }                                                              \
    } while (0)

using namespace ks;

static void testParseTime() {
    CHECK_EQ(ParseTime("1970-01-01T00:00:00Z"), int64_t(0));
    CHECK_EQ(ParseTime("2026-10-10T18:07:31.499738752Z"), int64_t(1791655651));
    CHECK_EQ(ParseTime("2026-10-10T19:07:31+01:00"), int64_t(1791655651));
    CHECK_EQ(ParseTime("2026-10-10T13:07:31.5-05:00"), int64_t(1791655651));
    CHECK_EQ(ParseTime("2000-02-29T00:00:00Z"), int64_t(951782400));
    CHECK_EQ(ParseTime("0001-01-01T00:00:00Z"), int64_t(-62135596800));  // Go's zero time
    CHECK_EQ(ParseTime(""), int64_t(0));
    CHECK_EQ(ParseTime("2026-10-10 18:07:31Z"), int64_t(0));
    CHECK_EQ(ParseTime("2026-10-10T18:07:31"), int64_t(0));  // no zone
}

static void testAgo() {
    CHECK_EQ(Ago(1000, 1030), std::string("just now"));
    CHECK_EQ(Ago(1000, 1000 + 4 * 60 + 59), std::string("4m ago"));
    CHECK_EQ(Ago(1000, 1000 + 2 * 3600), std::string("2h ago"));
    CHECK_EQ(Ago(1000, 1000 + 3 * 86400 + 5), std::string("3d ago"));
    CHECK_EQ(Ago(0, 1000), std::string("never"));
}

static void testParseSnapshot() {
    auto j = nlohmann::json::parse(R"({
        "monitor": "weather", "kind": "weather", "title": "Weather",
        "updated": "2026-10-10T18:07:31Z", "error": "site down", "subtitle": "Mazda3 · Automatic", "timely": true, "background": true,
        "relevant": {"from": "2026-10-10T18:00:00Z", "until": "2026-10-10T19:00:00Z"},
        "blocks": [
            {"type": "stats", "title": "Bristol", "stats": [
                {"label": "Now", "value": "13°C", "detail": "Clear", "tone": "accent", "series": [0, 0.4, 1.5]}
            ]},
            {"type": "table", "columns": [{"title": "Day"}, {"title": "High", "align": "right", "fill": true}],
             "rows": [[{"text": "Today", "url": "https://example.com", "detail": "dry"}, {"text": "15°", "tone": "bad"}]]},
            {"type": "list", "items": [{"title": "Car", "image": "https://example.com/a.jpg", "tone": "warn"}]},
            {"type": "text", "text": "hello", "unknown": {"nested": true}},
            {"type": "checklist", "addHint": "Add a task…", "deleteHint": "Put off a day", "noDelete": true, "movable": true, "switch": true, "downHint": "Later", "items": [{"id": "a1", "title": "Bins", "done": true}, {"id": "b2", "title": "Post", "slider": {"value": 140, "action": "brightness", "hint": "Brightness"}, "colour": {"value": "#ff8000", "action": "colour", "wheel": true, "presets": [{"label": "Warm white", "value": "2700K", "show": "#ffa757"}]}}]}
        ],
        "summary": [{"label": "Now", "value": "13°C", "tone": "good", "series": [1, 2]}, {"label": "Rain"}],
        "summaryStyle": "chips",
        "summaryBlock": {"type": "table", "columns": [{"title": ""}, {"title": "Today", "align": "right"}],
                         "rows": [[{"text": "Vorkath"}, {"text": "+12", "tone": "good"}]]}
    })");
    Snapshot s = ParseSnapshot(j);
    CHECK_EQ(s.summaryBlock.size(), size_t(1));
    CHECK_EQ(s.summaryBlock[0].rows[0][1].text, std::string("+12"));
    CHECK_EQ(s.monitor, std::string("weather"));
    CHECK_EQ(s.error, std::string("site down"));
    CHECK_EQ(s.subtitle, std::string("Mazda3 · Automatic"));
    CHECK(s.timely);
    CHECK(s.background);
    CHECK_EQ(s.updated, int64_t(1791655651));
    CHECK(!Relevant(s, 1791655200 - 1));
    CHECK(Relevant(s, 1791655200));
    CHECK(Relevant(s, 1791658799));
    CHECK(!Relevant(s, 1791658800));
    CHECK_EQ(s.blocks.size(), size_t(5));
    CHECK_EQ(s.blocks[4].addHint, std::string("Add a task…"));
    CHECK_EQ(s.blocks[4].deleteHint, std::string("Put off a day"));
    CHECK(s.blocks[4].noDelete && s.blocks[4].movable && s.blocks[4].switches);
    CHECK(!s.blocks[4].items[0].slider.present && !s.blocks[4].items[0].colour.present);
    CHECK(s.blocks[4].items[1].slider.present && s.blocks[4].items[1].slider.value == 100);
    CHECK(s.blocks[4].items[1].slider.action == "brightness" && s.blocks[4].items[1].slider.hint == "Brightness");
    CHECK(s.blocks[4].items[1].colour.present && s.blocks[4].items[1].colour.wheel);
    CHECK(s.blocks[4].items[1].colour.value == "#ff8000" && s.blocks[4].items[1].colour.action == "colour");
    CHECK(s.blocks[4].items[1].colour.presets.size() == 1 && s.blocks[4].items[1].colour.presets[0].value == "2700K");
    {
        float rgb[3];
        CHECK(ParseHexColour("#ff8000", rgb) && rgb[0] == 1.0f && rgb[2] == 0.0f);
        CHECK(HexColour(rgb) == "#ff8000");
        CHECK(IsAppName("lurk") && IsAppName("kitchen-sink2"));
        CHECK(!IsAppName("") && !IsAppName("..") && !IsAppName("a\\b") && !IsAppName("Lurk") && !IsAppName(std::string(33, 'a')));
        CHECK(!ParseHexColour("ff8000", rgb) && !ParseHexColour("#ff80zz", rgb) && !ParseHexColour("", rgb));
    }
    CHECK_EQ(s.blocks[4].downHint, std::string("Later"));
    CHECK(s.blocks[4].upHint.empty());
    CHECK_EQ(s.blocks[4].items[0].id, std::string("a1"));
    CHECK(s.blocks[4].items[0].done);
    CHECK(!s.blocks[4].items[1].done);
    CHECK_EQ(s.blocks[0].stats.size(), size_t(1));
    CHECK_EQ(s.blocks[0].stats[0].value, std::string("13°C"));
    CHECK(s.blocks[0].stats[0].tone == Tone::Accent);
    CHECK_EQ(s.blocks[0].stats[0].series.size(), size_t(3));
    CHECK(s.blocks[1].columns[1].align == Align::Right);
    CHECK(!s.blocks[1].columns[0].fill);
    CHECK(s.blocks[1].columns[1].fill);
    CHECK_EQ(s.summary.size(), size_t(2));
    CHECK_EQ(s.summaryStyle, std::string("chips"));
    CHECK_EQ(s.summary[0].value, std::string("13°C"));
    CHECK(s.summary[0].tone == Tone::Good);
    CHECK_EQ(s.summary[0].series.size(), size_t(2));
    CHECK_EQ(s.blocks[1].rows[0][0].url, std::string("https://example.com"));
    CHECK_EQ(s.blocks[1].rows[0][0].detail, std::string("dry"));
    CHECK(s.blocks[1].rows[0][1].detail.empty());
    CHECK(s.blocks[1].rows[0][1].tone == Tone::Bad);
    CHECK(s.blocks[2].items[0].tone == Tone::Warn);
    CHECK_EQ(s.blocks[3].text, std::string("hello"));

    // Wrong types and missing fields don't throw.
    Snapshot odd = ParseSnapshot(nlohmann::json::parse(R"({"monitor": 5, "blocks": {"x": 1}})"));
    CHECK(!odd.timely);
    CHECK(!odd.background);
    CHECK(!Relevant(odd, 1791655651));
    Snapshot open = ParseSnapshot(nlohmann::json::parse(R"({"relevant": {"until": "2026-10-10T19:00:00Z"}})"));
    CHECK(Relevant(open, 1791655651));
    CHECK(odd.monitor.empty());
    CHECK(odd.blocks.empty());
    CHECK(odd.summaryBlock.empty());
    CHECK(ParseSnapshot(nlohmann::json::parse(R"({"summaryBlock": null})")).summaryBlock.empty());
    CHECK_EQ(ParseSnapshot(nlohmann::json::parse(R"({"updated": "0001-01-01T00:00:00Z"})")).updated, int64_t(0));
}

static void testUseCompact() {
    CHECK(UseCompact(false, 1242, 906, 1));   // the usual window
    CHECK(!UseCompact(false, 5120, 1400, 1));  // maximised
    CHECK(UseCompact(false, 800, 1400, 1));   // narrow
    CHECK(UseCompact(false, 2484, 1812, 2));   // the usual window, at 200%
    // Near the boundary, the current choice sticks.
    CHECK(UseCompact(true, 1600, 1120, 1));
    CHECK(!UseCompact(false, 1600, 1080, 1));
    CHECK(!UseCompact(true, 1600, 1150, 1));
}

static void testSwitchGroup() {
    CHECK_EQ(SwitchGroup("Hallway 2"), std::string("Hallway"));
    CHECK_EQ(SwitchGroup("Living room 12"), std::string("Living room"));
    CHECK_EQ(SwitchGroup("Study"), std::string(""));
    CHECK_EQ(SwitchGroup("R2D2"), std::string(""));
    CHECK_EQ(SwitchGroup("12"), std::string(""));
}

static void testBrief() {
    Snapshot s = ParseSnapshot(nlohmann::json::parse(
        R"({"monitor":"food","summary":[{"label":"Avocado","value":"Saturday","brief":""},{"label":"Basil","value":"Tomorrow"}]})"));
    CHECK(s.summary.size() == 2);
    CHECK(s.summary[0].hasBrief);
    CHECK_EQ(s.summary[0].brief, std::string(""));
    CHECK(!s.summary[1].hasBrief);
}

static void testSpark() {
    Snapshot s = ParseSnapshot(nlohmann::json::parse(
        R"({"monitor":"stocks","summary":[{"label":"NVDA","value":"-3.50%","tone":"bad","tag":"pre","spark":{"points":[1,2,3],"ext":[2.5],"base":1.5,"tone":"good","extTone":"bad","faded":true}},{"label":"BP.","value":"+1%","spark":{"points":[1]}},{"label":"MU","value":"+1%"}]})"));
    CHECK(s.summary.size() == 3);
    const Stat& n = s.summary[0];
    CHECK_EQ(n.tag, std::string("pre"));
    CHECK(n.HasSpark());
    CHECK(n.spark.points.size() == 3 && n.spark.ext.size() == 1);
    CHECK(n.spark.hasBase && n.spark.base == 1.5f);
    CHECK(n.spark.tone == Tone::Good && n.spark.extTone == Tone::Bad && n.spark.faded);
    CHECK(!s.summary[1].HasSpark());  // one point isn't a line
    CHECK(!s.summary[2].HasSpark() && !s.summary[2].spark.hasBase);
}

static void testRelevance() {
    Snapshot s;
    s.monitor = "m";
    CHECK_EQ(SummaryFingerprint(s), uint64_t(0));
    s.summary = {Stat{"NVDA", "-3.17%"}};
    uint64_t a = SummaryFingerprint(s);
    CHECK(a != 0);
    s.summary[0].value = "-3.20%";
    CHECK(SummaryFingerprint(s) != a);
    // A short table's rows trading places isn't a change; a new row is.
    Snapshot t;
    Block b;
    b.type = "table";
    b.rows = {{Cell{"one"}}, {Cell{"two"}}};
    t.summaryBlock = {b};
    uint64_t f = SummaryFingerprint(t);
    std::swap(t.summaryBlock[0].rows[0], t.summaryBlock[0].rows[1]);
    CHECK_EQ(SummaryFingerprint(t), f);
    t.summaryBlock[0].rows[0] = {Cell{"three"}};
    CHECK(SummaryFingerprint(t) != f);

    int64_t now = 100000;
    News n;
    CHECK(PanelTier(s, n, now) == Tier::Middle);  // nothing known yet
    n.changed = now - 3600;
    CHECK(PanelTier(s, n, now) == Tier::Middle);
    n.changed = now - kStaleAfter;
    CHECK(PanelTier(s, n, now) == Tier::Stale);
    n.event = now - 600;  // an event: top for a while
    CHECK(PanelTier(s, n, now) == Tier::Top);
    n.event = now - kTopFor;
    CHECK(PanelTier(s, n, now) == Tier::Middle);
    // The server saying it matters now beats being stale.
    n.event = 0;
    s.relevantUntil = now + 60;
    CHECK(PanelTier(s, n, now) == Tier::Top);

    // A calm panel (Reddit): its summary changing isn't news, so it's low
    // until the server says it's relevant (a J-Mod's post) or it has an
    // event.
    {
        Snapshot c;
        c.calm = true;
        News cn;
        cn.changed = now - 60;
        CHECK(PanelTier(c, cn, now) == Tier::Stale);
        c.relevantUntil = now + 600;
        CHECK(PanelTier(c, cn, now) == Tier::Top);
        c.relevantUntil = 0;
        cn.event = now - kTopFor - 1;
        CHECK(PanelTier(c, cn, now) == Tier::Middle);
        cn.event = now - kStaleAfter;
        CHECK(PanelTier(c, cn, now) == Tier::Stale);
        CHECK(ParseSnapshot(nlohmann::json::parse(R"({"monitor": "reddit", "calm": true})")).calm);
    }

    std::vector<size_t> order = ByTier({Tier::Stale, Tier::Middle, Tier::Top, Tier::Middle, Tier::Top});
    CHECK(order == (std::vector<size_t>{2, 4, 1, 3, 0}));
}

static void testFitPanels() {
    // Rows of 50, gaps of 10: 300 high holds all four rows (240) with 60 over.
    std::vector<Panel> p = {{50, 150}, {50, 600}, {50, 80}, {50, 100}};
    auto shows = [](const Fit& f) {
        std::string s;
        for (Show v : f.show) s += v == Show::Full ? 'F' : 'r';
        return s;
    };
    // Plenty of room: everything opens.
    CHECK_EQ(shows(FitPanels(p, 2000, 10)), std::string("FFFF"));
    // The first opens (+100), the second wouldn't fit, the third and
    // fourth open (+30, +50). The second stays a row: never cut short to
    // the 74 left over.
    CHECK_EQ(shows(FitPanels(p, 500, 10)), std::string("FrFF"));
    // At 400 the fourth no longer fits.
    CHECK_EQ(shows(FitPanels(p, 400, 10)), std::string("FrFr"));
    // Pins win: a closed one stays closed and an open one opens first,
    // at its full size, even when it doesn't fit.
    p[0].pin = Pin::Closed;
    p[1].pin = Pin::Open;
    CHECK_EQ(shows(FitPanels(p, 500, 10)), std::string("rFrr"));
    // Stale panels don't open by themselves, nor take the space left, but
    // a pin still opens one.
    {
        std::vector<Panel> q = {{50, 150}, {50, 100}, {50, 80}};
        q[0].stale = true;
        CHECK_EQ(shows(FitPanels(q, 2000, 10)), std::string("rFF"));
        q[2].stale = true;
        CHECK_EQ(shows(FitPanels(q, 250, 10)), std::string("rFr"));
        q[0].pin = Pin::Open;
        CHECK_EQ(shows(FitPanels(q, 2000, 10)), std::string("FFr"));
    }
    // Unmeasured panels stay as rows.
    CHECK_EQ(shows(FitPanels({{50, 0}, {50, 100}}, 2000, 10)), std::string("rF"));
}

static void testGpuUtilisation() {
    // Two processes on the 3D engine add up; the video engine is separate;
    // the busiest engine wins. Junk names are ignored.
    std::vector<std::pair<std::string, double>> in = {
        {"pid_100_luid_0x00000000_0x0000D1A5_phys_0_eng_0_engtype_3D", 30},
        {"pid_200_luid_0x00000000_0x0000D1A5_phys_0_eng_0_engtype_3D", 15},
        {"pid_300_luid_0x00000000_0x0000D1A5_phys_0_eng_3_engtype_VideoDecode", 40},
        {"something else", 99},
    };
    CHECK_EQ(GpuUtilisation(in), 45.0f);
    in.push_back({"pid_400_luid_0x00000000_0x0000D1A5_phys_0_eng_0_engtype_3D", 90});
    CHECK_EQ(GpuUtilisation(in), 100.0f);  // capped
    CHECK_EQ(GpuUtilisation({}), 0.0f);
}

static void testLocalPanels() {
    constexpr uint64_t GB = 1024ull * 1024 * 1024;
    CHECK_EQ(FormatBytes(512ull * 1024 * 1024), std::string("512 MB"));
    CHECK_EQ(FormatBytes(14 * GB + GB / 5), std::string("14.2 GB"));
    CHECK_EQ(FormatBytes(2048 * GB), std::string("2.0 TB"));
    CHECK(LoadTone(84) == Tone::None);
    CHECK(LoadTone(85) == Tone::Warn);
    CHECK(LoadTone(95) == Tone::Bad);

    PcHistory h;
    for (int i = 0; i < 70; i++) h.Add({float(i), 50, 8 * GB, 32 * GB, 0, 0, "RTX"});
    Snapshot pc = h.Build(1000);
    CHECK(IsLocal(pc));
    CHECK_EQ(pc.title, std::string("This PC"));
    CHECK_EQ(pc.blocks.size(), size_t(1));
    const auto& st = pc.blocks[0].stats;
    CHECK_EQ(st.size(), size_t(4));
    CHECK_EQ(st[0].value, std::string("69%"));
    CHECK_EQ(st[0].series.size(), PcHistory::kLength);  // a minute kept
    CHECK_EQ(st[0].top, 100.0f);                        // percentages on a fixed scale
    CHECK_EQ(st[1].value, std::string("25%"));
    CHECK_EQ(st[1].detail, std::string("8.0 GB / 32.0 GB"));
    // Room for the most each can show, so the tiles don't shift.
    CHECK_EQ(st[0].widestValue, std::string("100%"));
    CHECK_EQ(st[1].widestDetail, std::string("32.0 GB / 32.0 GB"));
    CHECK(st[2].widestDetail.empty());
    CHECK_EQ(st[2].detail, std::string("RTX"));
    CHECK_EQ(st[3].value, std::string("–"));  // no VRAM reading
    CHECK(st[3].tone == Tone::Muted);
    CHECK_EQ(pc.summary.size(), size_t(4));
    CHECK(pc.summary[2].detail.empty());  // the GPU's name only in the full panel

    CHECK(pc.summary[0].detail.empty());  // no temperatures read: no extras

    // Temperatures and the GPU fan: details of the CPU and GPU tiles.
    PcHistory t;
    PcSample hot{50, 20, 8 * GB, 32 * GB, 4 * GB, 16 * GB, "RTX"};
    hot.cpuTemp = 59.6f, hot.gpuTemp = 88, hot.gpuFan = 52;
    t.Add(hot);
    Snapshot tp = t.Build(1000);
    const auto& ts = tp.blocks[0].stats;
    CHECK_EQ(ts.size(), size_t(4));
    CHECK_EQ(ts[0].detail, std::string("60°C"));
    CHECK_EQ(ts[0].widestDetail, std::string("100°C"));
    CHECK(ts[0].tone == Tone::None);
    CHECK_EQ(ts[2].detail, std::string("88°C · fan 52%"));  // in place of the name
    CHECK_EQ(ts[2].widestDetail, std::string("100°C · fan 100%"));
    CHECK(ts[2].tone == Tone::Bad);  // hot, though only 20% busy
    CHECK_EQ(tp.summary.size(), size_t(4));
    CHECK_EQ(tp.summary[2].detail, std::string("88°C · fan 52%"));
    // A reading that drops out (Afterburner closed) shows as "–".
    PcSample gone = hot;
    gone.cpuTemp = -1;
    t.Add(gone);
    tp = t.Build(1001);
    CHECK_EQ(tp.blocks[0].stats[0].detail, std::string("–"));
    CHECK(CpuTempTone(80) == Tone::Warn);
    CHECK(GpuTempTone(79) == Tone::None);

    Snapshot d = DrivesSnapshot({{"C:\\", "", 1000 * GB, 40 * GB}, {"D:\\", "Games", 2000 * GB, 1000 * GB}, {"E:\\", "", 0, 0}}, 1000);
    CHECK_EQ(d.blocks[0].rows.size(), size_t(2));  // the empty drive is skipped
    CHECK_EQ(d.blocks[0].rows[0][0].text, std::string("C:"));
    CHECK_EQ(d.blocks[0].rows[0][1].text, std::string("Local Disk"));
    CHECK_EQ(d.blocks[0].rows[0][2].text, std::string("96%"));
    CHECK(d.blocks[0].rows[0][2].tone == Tone::Bad);
    CHECK_EQ(d.blocks[0].rows[1][2].text, std::string("50%"));
    CHECK(d.blocks[0].columns[1].fill);
    CHECK_EQ(d.summary.size(), size_t(2));
    CHECK_EQ(d.summary[1].detail, std::string("1000.0 GB free"));
    // The drives join This PC: their table under its stats, their tiles
    // after its own.
    Snapshot all = WithDrives(pc, d);
    CHECK_EQ(all.monitor, std::string("local:pc"));
    CHECK_EQ(all.blocks.size(), pc.blocks.size() + 1);
    CHECK_EQ(all.blocks.back().type, std::string("table"));
    CHECK_EQ(all.blocks.back().title, std::string("Drives"));
    CHECK_EQ(all.summary.size(), pc.summary.size() + 2);
    CHECK_EQ(all.summary.back().label, std::string("D:"));
    CHECK_EQ(d.summary[1].widestValue, std::string("100%"));
    // Drawn as bars of how full each is, the first starting their group.
    CHECK(d.summary[0].bar && d.summary[0].hasLevel);
    CHECK(std::fabs(d.summary[0].level - 0.96f) < 0.001f);
    CHECK(d.summary[0].group && !d.summary[1].group);
    CHECK_EQ(DrivesSnapshot({}, 0).blocks[0].type, std::string("text"));
}

static void testMedia() {
    CHECK_EQ(AppName("Spotify.exe"), std::string("Spotify"));
    CHECK_EQ(AppName("MSEdge"), std::string("Edge"));
    CHECK_EQ(AppName("308046B0AF4A39CB"), std::string("Firefox"));
    CHECK_EQ(AppName("Microsoft.ZuneMusic_8wekyb3d8bbwe!Microsoft.ZuneMusic"), std::string("Media Player"));
    CHECK_EQ(AppName("Tidal.exe"), std::string("Tidal"));
    CHECK_EQ(AppName("Some.App_abc!App"), std::string("Some.App_abc"));
    CHECK_EQ(StripEmoji("Big win \xF0\x9F\x98\x82\xF0\x9F\x94\xA5 tonight \xE2\x9D\xA4\xEF\xB8\x8F"),
             std::string("Big win tonight"));
    CHECK_EQ(StripEmoji("Café – Σίγουρα, Привет"), std::string("Café – Σίγουρα, Привет"));  // kept
    CHECK_EQ(FormatTime(185), std::string("3:05"));
    CHECK_EQ(FormatTime(3723), std::string("1:02:03"));
    CHECK_EQ(FormatTime(-4), std::string("0:00"));

    CHECK(MediaSnapshot({}, 0).blocks.empty());  // nothing playing: no panel
    NowPlaying np;
    np.active = true;
    np.title = "Song";
    np.artist = "Band";
    np.album = "Record";
    np.app = "Spotify";
    np.image = "media:1";
    np.media.playing = true;
    np.media.duration = 200;
    np.media.id = "Spotify.exe\nSong";
    Snapshot s = MediaSnapshot({np}, 1000);
    CHECK(IsLocal(s));
    CHECK_EQ(s.blocks[0].type, std::string("media"));
    CHECK_EQ(s.blocks[0].items[0].subtitle, std::string("Band"));
    CHECK_EQ(s.blocks[0].items[0].detail, std::string("Record · Spotify"));
    CHECK_EQ(s.blocks[0].items[0].image, std::string("media:1"));
    CHECK_EQ(s.blocks[0].media.duration, 200.0);
    CHECK_EQ(s.blocks[0].media.id, std::string("Spotify.exe\nSong"));
    CHECK_EQ(s.summary[0].label, std::string("Now playing"));
    CHECK_EQ(s.summary[0].detail, std::string("Band · Spotify"));
    np.media.playing = false;
    CHECK_EQ(MediaSnapshot({np}, 1000).summary[0].label, std::string("Paused"));

    // Several sessions stack, in the order given; inactive ones are left out.
    NowPlaying video;
    video.active = true;
    video.title = "A video";
    video.app = "Firefox";
    video.media.playing = true;
    NowPlaying old = video;
    old.active = false;
    s = MediaSnapshot({video, old, np}, 1000);
    CHECK_EQ(s.blocks.size(), size_t(2));
    CHECK_EQ(s.blocks[0].items[0].title, std::string("A video"));
    CHECK_EQ(s.blocks[1].items[0].title, std::string("Song"));
    CHECK_EQ(s.summary.size(), size_t(2));
    CHECK_EQ(s.summary[1].label, std::string("Paused"));
}

static void testArrange() {
    using V = std::vector<std::string>;
    V defaults = {"pc", "calendar", "todo", "stocks", "drives"};
    CHECK(Arrange(defaults, {}) == defaults);
    CHECK(Arrange(defaults, {"stocks", "pc", "drives", "calendar", "todo"}) == V({"stocks", "pc", "drives", "calendar", "todo"}));
    // A new panel (media, after pc by default) slots in after pc; a removed
    // one (gone) is dropped.
    defaults = {"pc", "media", "calendar", "todo", "stocks", "drives"};
    CHECK(Arrange(defaults, {"stocks", "pc", "gone", "drives", "calendar", "todo"}) ==
          V({"stocks", "pc", "media", "drives", "calendar", "todo"}));
    // A new first panel goes first.
    CHECK(Arrange({"new", "a", "b"}, {"b", "a"}) == V({"new", "b", "a"}));

    V order = {"a", "b", "c", "d"};
    CHECK(Move(order, "d", "b", false) == V({"a", "d", "b", "c"}));
    CHECK(Move(order, "a", "c", true) == V({"b", "c", "a", "d"}));
    CHECK(Move(order, "b", "b", true) == order);
    CHECK(Move(order, "x", "b", true) == order);
}

static void testOled() {
    // Eight points round a circle, three minutes apart, then round again.
    std::set<std::pair<float, float>> points;
    for (int64_t t = 0; t < 8 * 180; t += 180) points.insert(OledShift(t, 6));
    CHECK_EQ(points.size(), size_t(8));
    CHECK(OledShift(0, 6) == std::make_pair(6.0f, 0.0f));
    CHECK(OledShift(179, 6) == OledShift(0, 6));
    CHECK(OledShift(2 * 180, 6) == std::make_pair(0.0f, 6.0f));
    CHECK(OledShift(8 * 180, 6) == OledShift(0, 6));
    for (const auto& [x, y] : points) CHECK(x * x + y * y <= 37);

    CHECK(!OledSwapSides(0));
    CHECK(OledSwapSides(3600));
    CHECK(!OledSwapSides(7200 + 59));

    CHECK(!OledDim(1000, 1000, 0));
    CHECK(!OledDim(1000 + 599, 1000, 0));
    CHECK(OledDim(1000 + 600, 1000, 0));
    CHECK(!OledDim(1000 + 600, 1000, 1000 + 700));  // woken by something new
}

static void testParseEvent() {
    Event e = ParseEvent(nlohmann::json::parse(
        R"({"id": 42, "monitor": "nfl", "key": "final:1", "time": "2026-10-10T18:07:31Z",
            "title": "Final: TB 24 – 16 DAL", "priority": "high", "quiet": true})"));
    CHECK_EQ(e.id, int64_t(42));
    CHECK_EQ(e.title, std::string("Final: TB 24 – 16 DAL"));
    CHECK(e.priority == Priority::High);
    CHECK(e.quiet);
    CHECK(ParseEvent(nlohmann::json::object()).priority == Priority::Normal);
}

static Snapshot snap(const std::string& id) {
    Snapshot s;
    s.monitor = id;
    s.title = "T" + id;
    return s;
}

static void testModel() {
    Model m;
    m.BeginSync();
    m.ApplySnapshot(snap("a"));
    m.ApplySnapshot(snap("b"));
    m.EndSync();
    m.ApplySnapshot(snap("c"));  // a live update for a new monitor
    CHECK_EQ(m.Snapshots().size(), size_t(3));

    // Reconnect: the server now has b and a, in that order, and no c.
    m.BeginSync();
    m.ApplySnapshot(snap("b"));
    m.ApplySnapshot(snap("a"));
    m.EndSync();
    CHECK_EQ(m.Snapshots().size(), size_t(2));
    CHECK_EQ(m.Snapshots()[0].monitor, std::string("b"));
    CHECK_EQ(m.Snapshots()[1].monitor, std::string("a"));
    CHECK_EQ(m.TitleOf("a"), std::string("Ta"));
    CHECK_EQ(m.TitleOf("zzz"), std::string("zzz"));

    Event e;
    e.id = 2;
    CHECK(m.AddEvent(e));
    CHECK(!m.AddEvent(e));
    // An updated copy replaces it, without counting as new.
    e.title = "AMD down 0.71% today", e.quiet = true;
    CHECK(!m.AddEvent(e));
    CHECK_EQ(m.Events().front().title, std::string("AMD down 0.71% today"));
    CHECK(m.Events().front().quiet);
    CHECK_EQ(m.Events().size(), size_t(1));
    e.title.clear(), e.quiet = false;
    e.id = 5;
    CHECK(m.AddEvent(e));
    e.id = 3;
    CHECK(m.AddEvent(e));
    CHECK_EQ(m.Events().front().id, int64_t(5));
    CHECK_EQ(m.Events()[1].id, int64_t(3));
    CHECK_EQ(m.LastEventID(), int64_t(5));

    for (int i = 10; i < 10 + int(Model::kMaxEvents) + 5; i++) {
        e.id = i;
        m.AddEvent(e);
    }
    CHECK_EQ(m.Events().size(), Model::kMaxEvents);

    // Clearing: one, then all; neither comes back when history is replayed,
    // but newer events still arrive.
    Model c;
    for (int i = 1; i <= 4; i++) {
        e.id = i;
        c.AddEvent(e);
    }
    c.Clear(3);
    CHECK_EQ(c.Events().size(), size_t(3));
    e.id = 3;
    CHECK(!c.AddEvent(e));
    CHECK(c.GetCleared().ids.count(3));
    c.ClearAll();
    CHECK(c.Events().empty());
    CHECK_EQ(c.GetCleared().through, int64_t(4));
    CHECK(c.GetCleared().ids.empty());
    e.id = 2;
    CHECK(!c.AddEvent(e));
    e.id = 5;
    CHECK(c.AddEvent(e));
    CHECK_EQ(c.LastEventID(), int64_t(5));

    // After a restart: what was cleared before is dropped, the rest kept.
    Model r;
    for (int i = 1; i <= 6; i++) {
        e.id = i;
        r.AddEvent(e);
    }
    Model::Cleared saved;
    saved.through = 2;
    saved.ids = {1, 5};
    r.SetCleared(saved);
    CHECK_EQ(r.Events().size(), size_t(3));
    CHECK_EQ(r.Events().front().id, int64_t(6));
    CHECK_EQ(r.Events().back().id, int64_t(3));
    CHECK_EQ(r.GetCleared().ids.size(), size_t(1));
    for (int i = 100; i < 100 + int(Model::kMaxCleared) + 10; i++) r.Clear(i);
    CHECK_EQ(r.GetCleared().ids.size(), Model::kMaxCleared);
    CHECK(!r.GetCleared().ids.count(5));
}

static void testSse() {
    SseParser p;
    std::vector<SseMessage> out;
    // Split mid-line and mid-CRLF, with a heartbeat comment and a
    // multi-line data field.
    p.Feed("id: 7\r\nevent: event\r", out);
    p.Feed("\ndata: {\"a\":1}\r\n\r\n: ping\n\n", out);
    p.Feed("event: snapshot\ndata: x\ndata:y\n", out);
    CHECK_EQ(out.size(), size_t(1));
    p.Feed("\n", out);
    p.Feed("data: no event name\n\n", out);
    p.Feed("event: empty\n\n", out);  // no data: nothing dispatched
    CHECK_EQ(out.size(), size_t(3));
    CHECK_EQ(out[0].id, std::string("7"));
    CHECK_EQ(out[0].event, std::string("event"));
    CHECK_EQ(out[0].data, std::string("{\"a\":1}"));
    CHECK_EQ(out[1].event, std::string("snapshot"));
    CHECK_EQ(out[1].data, std::string("x\ny"));
    CHECK_EQ(out[1].id, std::string("7"));  // the ID carries over
    CHECK_EQ(out[2].event, std::string("message"));
}

static void testPrivate() {
    Snapshot s = ParseSnapshot(nlohmann::json::parse(R"({
        "monitor": "stocks",
        "summary": [{"label": "Today", "value": "+£10", "private": true, "lead": true}, {"label": "AMD", "value": "+1%", "bar": true, "level": 0.5}],
        "blocks": [
            {"type": "stats", "private": true, "stats": [{"label": "Portfolio", "value": "£1,000"}]},
            {"type": "stats", "stats": [{"label": "Mine", "value": "£5", "private": true}, {"label": "Public", "value": "1"}]},
            {"type": "stats", "stats": [{"label": "Only mine", "value": "£5", "private": true}]},
            {"type": "table", "private": true, "columns": [{"title": "Day"}]},
            {"type": "table", "columns": [{"title": "Symbol"}]}
        ]})"));
    CHECK(HasPrivate(s));
    CHECK(s.blocks[0].isPrivate);
    CHECK(s.summary[0].isPrivate);
    CHECK(s.summary[0].lead);
    CHECK(!s.summary[1].lead);
    CHECK(!s.summary[0].bar);
    CHECK(s.summary[1].bar && s.summary[1].hasLevel && s.summary[1].level == 0.5f);
    CHECK(!SummaryOnly(s));
    Snapshot only = ParseSnapshot(nlohmann::json::parse(R"({"monitor": "claude", "summary": [{"label": "Week", "value": "1%"}]})"));
    CHECK(SummaryOnly(only));

    Snapshot hidden = WithoutPrivate(s);
    CHECK(!HasPrivate(hidden));
    CHECK_EQ(hidden.summary.size(), size_t(1));
    CHECK_EQ(hidden.summary[0].label, std::string("AMD"));
    CHECK_EQ(hidden.blocks.size(), size_t(2));
    CHECK_EQ(hidden.blocks[0].stats.size(), size_t(1));
    CHECK_EQ(hidden.blocks[0].stats[0].label, std::string("Public"));
    CHECK_EQ(hidden.blocks[1].columns[0].title, std::string("Symbol"));

    CHECK(!HasPrivate(ParseSnapshot(nlohmann::json::parse(R"({"blocks": [{"type": "text", "text": "hi"}]})"))));
}

// Recorder is a canvas that keeps the bounds of what's drawn.
struct Recorder : Canvas {
    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    int shapes = 0;
    void see(Vec2f p, float rx, float ry) {
        minX = std::min(minX, p.x - rx), maxX = std::max(maxX, p.x + rx);
        minY = std::min(minY, p.y - ry), maxY = std::max(maxY, p.y + ry);
        shapes++;
    }
    void see(Vec2f p, float r) { see(p, r, r); }
    void Circle(Vec2f c, float r, Rgba) override { see(c, r); }
    // Rotated ellipses are small, nearly round or barely turned: their
    // radii do.
    void Ellipse(Vec2f c, float rx, float ry, float, Rgba) override { see(c, rx, ry); }
    void Line(Vec2f a, Vec2f b, float w, Rgba) override { see(a, w / 2), see(b, w / 2); }
    void Polygon(const Vec2f* p, int n, Rgba) override {
        for (int i = 0; i < n; i++) see(p[i], 0);
    }
};

static void testWeatherIcons() {
    // Each stays inside its square and draws something; unknown names
    // draw nothing.
    IconColours col;
    for (const char* n : {"sun", "moon", "sun-cloud", "moon-cloud", "cloud", "fog", "drizzle", "rain", "showers", "snow", "storm"}) {
        CHECK(IsWeatherIcon(n));
        Recorder r;
        DrawWeatherIcon(r, n, {10, 20}, 50, col);
        CHECK(r.shapes > 0);
        CHECK(r.minX >= 10 && r.maxX <= 60 && r.minY >= 20 && r.maxY <= 70);
    }
    CHECK(!IsWeatherIcon("tornado"));
    Recorder none;
    DrawWeatherIcon(none, "tornado", {0, 0}, 50, col);
    CHECK_EQ(none.shapes, 0);
    Snapshot snap = ParseSnapshot(nlohmann::json::parse(
        R"({"summary": [{"label": "13:00", "value": "18°", "icon": "rain", "level": 0.6}, {"level": 3}, {"url": "https://example.com/", "open": "trashbox"}, {"level": 0}]})"));
    CHECK_EQ(snap.summary[0].icon, std::string("rain"));
    CHECK_EQ(snap.summary[2].url, std::string("https://example.com/"));
    CHECK_EQ(snap.summary[2].open, std::string("trashbox"));
    CHECK(snap.paste.empty());
    CHECK_EQ(ParseSnapshot(nlohmann::json::parse(R"({"paste": "Log it"})")).paste, std::string("Log it"));
    CHECK(snap.summary[0].url.empty());
    CHECK(std::fabs(snap.summary[0].level - 0.6f) < 1e-6f);
    CHECK_EQ(snap.summary[1].level, 1.0f);  // clamped
    CHECK_EQ(snap.summary[2].level, 0.0f);
    CHECK(!snap.summary[2].hasLevel);
    CHECK(snap.summary[3].hasLevel);  // 0% still draws
}

// drawn checks a frame of Mag stays in his space: above Recent or in the
// space at the bottom, 68 units tall (4 below the floor), or reaching up
// to the panel's edge when he's up there; across, only once he's in sight.
static void drawn(const Cat& c, double t, const CatWorld& w, CatStyle style = kCatStyle) {
    for (const Vec2f& paw : c.pose.paw) CHECK(paw.y <= 0.01f);
    CHECK(std::isfinite(c.x) && std::fabs(c.facing) <= 1);
    CHECK(c.look >= 0 && c.look <= 1 && c.purr >= 0 && c.purr <= 1);
    Recorder r;
    DrawCat(r, c, t, {0, 0}, 1, style);
    CHECK(r.shapes > 30);
    float half = c.place == CatPlace::Top ? w.half : w.gapHalf;
    bool up = c.action == CatAction::Perch || c.action == CatAction::KnockOff;
    if (!up) {
        CHECK(r.maxY <= 4);
        CHECK(r.minY >= -64);
    } else {
        CHECK(r.minY >= -w.ledge - 64);
        CHECK(r.maxY <= 4);
    }
    // Walking out of sight, and props sliding in, go past the ends.
    bool going = c.action == CatAction::Walk || c.action == CatAction::Box;
    if (!going) CHECK(r.minX >= -half && r.maxX <= half);
}

static void testCat() {
    // Left alone above Recent, at a narrow and a wide column, he stays in
    // his space. He sleeps most of the time, but wakes, yawns, walks, and
    // gets up to all sorts, never jumping from one frame to the next.
    for (float half : {60.0f, 120.0f, 150.0f}) {
        Mag mag;
        CatWorld w;
        w.half = half;
        std::set<int> did, beds;
        bool licked = false, looked = false, leapt = false, drank = false, batted = false, yawned = false;
        int asleep = 0, frames = 0;
        Cat prev = mag.Step(0, w);
        for (double t = 0.05; t < 4000; t += 0.05, frames++) {
            Cat c = mag.Step(t, w);
            drawn(c, t, w);
            CHECK(c.place == CatPlace::Top);
            did.insert(int(c.action));
            if (c.asleep >= 1) beds.insert(int(c.bed));
            licked = licked || c.pose.tongue > 0.9f;
            looked = looked || c.look > 0.99f;
            leapt = leapt || c.lift > 9;
            yawned = yawned || c.pose.yawn > 0.9f;
            drank = drank || (c.action == CatAction::Drink && c.bowl.alpha >= 1 && c.bowl.fill < 0.5f);
            batted = batted || (c.action == CatAction::Hunt && c.toy.lift > 2);
            // Props only while he's busy with them.
            if (c.action != CatAction::Drink) CHECK(c.bowl.alpha == 0);
            if (c.action != CatAction::Hunt) CHECK(c.toy.alpha == 0);
            if (c.action != CatAction::Box) CHECK(c.box.alpha == 0);
            CHECK(c.mug.alpha == 0 && c.food.alpha == 0);  // no panel edge, no mealtime
            CHECK(c.lift >= 0);
            // No jumps, and he turns round only by turning.
            CHECK(std::fabs(c.x - prev.x) < 5);
            CHECK(std::fabs(c.pose.head.y - prev.pose.head.y) < 3);
            CHECK(std::fabs(c.lift - prev.lift) < 3);
            CHECK(std::fabs(c.look - prev.look) < 0.2f);
            if (c.facing != prev.facing) CHECK(prev.turn > 0.9f);
            asleep += c.asleep >= 1;
            prev = c;
        }
        CHECK(yawned && licked && looked);
        CHECK(asleep > frames / 2);
        for (CatAction a : {CatAction::Stir, CatAction::Groom, CatAction::Scratch, CatAction::Blink, CatAction::Knead, CatAction::Walk})
            CHECK(did.count(int(a)));
        CHECK(did.count(int(CatAction::Drink)) && drank);
        // No perching up here, and sprints only in a wide column; a narrow
        // column has no room to chase a toy or get in a box (a pounce only
        // from near one end of it).
        CHECK(!did.count(int(CatAction::Perch)) && !did.count(int(CatAction::KnockOff)));
        CHECK(did.count(int(CatAction::Zoomies)) == (half > 115));
        CHECK(leapt == (did.count(int(CatAction::Pounce)) > 0));
        if (half > 100) CHECK(leapt);
        CHECK(batted == (half > 100));
        CHECK(did.count(int(CatAction::Box)) == (half > 100));
        // He sleeps curled, as a loaf and on his side; never belly up when
        // it isn't warm.
        CHECK(beds.count(int(CatBed::Curl)) && beds.count(int(CatBed::Loaf)) && beds.count(int(CatBed::Side)));
        CHECK(!beds.count(int(CatBed::Belly)));
    }

    // With room at the bottom, he goes down there (off the right, in from
    // the left), sprints, perches on the panel's edge, knocks the mug off,
    // and comes back up. Warm, he sleeps belly up too.
    {
        Mag mag;
        CatWorld w;
        w.half = 94, w.gapHalf = 280, w.ledge = 160, w.warm = true;
        std::set<int> did, beds;
        bool down = false, back = false, fell = false;
        Cat prev = mag.Step(0, w);
        for (double t = 0.05; t < 40000; t += 0.05) {
            Cat c = mag.Step(t, w);
            drawn(c, t, w);
            did.insert(int(c.action));
            if (c.asleep >= 1) beds.insert(int(c.bed));
            if (c.place != prev.place) {
                // Out of sight on one side, in from out of sight on the other.
                CHECK(c.action == CatAction::Walk);
                CHECK(prev.x > (prev.place == CatPlace::Top ? w.half : w.gapHalf) + 40);
                CHECK(c.x < -(c.place == CatPlace::Top ? w.half : w.gapHalf) - 40);
                down = down || c.place == CatPlace::Bottom;
                back = back || c.place == CatPlace::Top;
            } else {
                CHECK(std::fabs(c.x - prev.x) < 5);
            }
            if (c.action == CatAction::KnockOff && c.mug.alpha > 0 && c.mug.lift == 0) fell = true;
            if (c.action == CatAction::Perch && c.lift == w.ledge) CHECK(c.ground == w.ledge);
            prev = c;
        }
        CHECK(down && back && fell);
        for (CatAction a : {CatAction::Zoomies, CatAction::Perch, CatAction::KnockOff, CatAction::Box})
            CHECK(did.count(int(a)));
        CHECK(beds.count(int(CatBed::Belly)));
    }

    // He goes down only now and then, and stays two or three minutes.
    {
        Mag mag;
        CatWorld w;
        w.half = 94, w.gapHalf = 280, w.ledge = 175;
        bool in = false;
        double since = 0, down = 0, T = 36000;
        int visits = 0;
        for (double t = 0; t < T; t += 0.05) {
            bool b = mag.Step(t, w).place == CatPlace::Bottom;
            if (b && !in) since = t, visits++;
            if (!b && in) CHECK(t - since >= 110 && t - since <= 190);
            down += b ? 0.05 : 0;
            in = b;
        }
        CHECK(visits >= 10 && visits <= 50);
        CHECK(down < 0.2 * T);
    }

    // When the space at the bottom closes while he's there, he's straight
    // back in at the top, from the left.
    {
        Mag mag;
        CatWorld w;
        w.half = 94, w.gapHalf = 280, w.ledge = 160;
        double t = 0;
        Cat c;
        for (; t < 20000; t += 0.05) {
            c = mag.Step(t, w);
            if (c.place == CatPlace::Bottom && c.action == CatAction::Sleep) break;
        }
        CHECK(c.place == CatPlace::Bottom);
        w.gapHalf = 0;
        mag.Step(t += 0.05, w);
        c = mag.Step(t += 0.05, w);
        CHECK(c.place == CatPlace::Top && c.action == CatAction::Walk && c.x < -w.half);
        for (int i = 0; i < 400; i++) c = mag.Step(t += 0.05, w);
        CHECK(c.place == CatPlace::Top && std::fabs(c.x) <= w.half);
    }

    // Mealtimes: five minutes before 07:30 he's waiting, saying so, and at
    // 07:30 his food comes; once a day.
    {
        Mag mag;
        CatWorld w;
        w.half = 120, w.clock = 7 * 3600 + 20 * 60;
        bool waited = false, said = false, ate = false;
        double atFood = 0;
        for (double t = 0; t < 1200; t += 0.05) {
            w.clock = float(7 * 3600 + 20 * 60 + t);
            Cat c = mag.Step(t, w);
            drawn(c, t, w);
            waited = waited || c.action == CatAction::Wait;
            said = said || c.say > 0.9f;
            if (c.action == CatAction::Eat && c.food.alpha >= 1 && !ate) ate = true, atFood = w.clock;
        }
        CHECK(waited && said && ate);
        CHECK(atFood >= 7.5f * 3600 - 5 && atFood < 7.5f * 3600 + 30);
        // The same day again: no second breakfast.
        bool again = false;
        for (double t = 1200; t < 2400; t += 0.05) {
            w.clock = float(7 * 3600 + 25 * 60 + (t - 1200) / 4);
            again = again || mag.Step(t, w).action == CatAction::Wait;
        }
        CHECK(!again);
    }

    // Stroked, he purrs and stays put; four strokes in a few seconds and he
    // lashes his tail and walks off. Something new arriving lifts his head.
    {
        Mag mag;
        CatWorld w;
        w.half = 150;
        double t = 0;
        Cat c = mag.Step(t, w);
        while (c.action != CatAction::Sleep) c = mag.Step(t += 0.05, w);
        float headY = c.pose.head.y;
        CatInput news;
        news.event = true;
        mag.Step(t += 0.05, w, news);
        for (int i = 0; i < 20; i++) c = mag.Step(t += 0.05, w);
        CHECK(c.pose.head.y < headY - 3);
        for (int i = 0; i < 100; i++) c = mag.Step(t += 0.05, w);
        CatInput click;
        click.click = true;
        c = mag.Step(t += 0.05, w, click);
        float x = c.x;
        for (int i = 0; i < 20; i++) c = mag.Step(t += 0.05, w);
        CHECK(c.purr > 0.9f && c.x == x && c.action == CatAction::Sleep);
        bool lashed = false, moved = false;
        for (int i = 0; i < 3; i++) mag.Step(t += 0.5, w, click);
        for (int i = 0; i < 600; i++) {
            c = mag.Step(t += 0.05, w);
            lashed = lashed || c.action == CatAction::Lash;
            moved = moved || std::fabs(c.x - x) > 20;
        }
        CHECK(lashed && moved);
    }
}

static void testCatStyles() {
    // Drawn in any style he stays inside his space, over many episodes at
    // a narrow and a wide column and down in the space below the panels,
    // in every pose (the loaf, on his side, belly up, perched, in a box).
    for (CatStyle style : {CatStyle::Classic, CatStyle::Sleek, CatStyle::Moonlit, CatStyle::Fluffy, CatStyle::Backlit}) {
        for (float half : {60.0f, 150.0f}) {
            Mag mag;
            CatWorld w;
            w.half = half, w.warm = true;
            if (half > 100) w.gapHalf = 280, w.ledge = 160;
            for (double t = 0; t < 8000; t += 1.0 / 10) drawn(mag.Step(t, w), t, w, style);
        }
        // Facing the other way he's the same drawing mirrored, at any
        // point in a turn or a look round.
        for (float turn : {0.0f, 0.3f, 0.5f, 0.8f}) {
            for (float look : {0.0f, 0.6f, 1.0f}) {
                Cat c = Mag().Step(13.5, CatWorld{150});
                c.x = 0, c.turn = turn, c.look = look;
                Recorder right, left;
                DrawCat(right, c, 0, {0, 0}, 1, style);
                c.facing = -c.facing;
                DrawCat(left, c, 0, {0, 0}, 1, style);
                CHECK_EQ(right.shapes, left.shapes);
                CHECK(std::fabs(right.minX + left.maxX) < 0.01f && std::fabs(right.maxX + left.minX) < 0.01f);
                CHECK(std::fabs(right.minY - left.minY) < 0.01f && std::fabs(right.maxY - left.maxY) < 0.01f);
            }
        }
    }
}

static ImDrawVert vert(float x, float y, float u, float v, ImU32 col = IM_COL32(255, 255, 255, 255)) {
    ImDrawVert d;
    d.pos = ImVec2(x, y);
    d.uv = ImVec2(u, v);
    d.col = col;
    return d;
}

static void testRetro() {
    const ImTextureID font = 1, image = 2;
    const ImVec2 white(0.5f, 0.5f);
    ImDrawList dl(nullptr);
    // A shape (white pixel), then a glyph's quad, then an image.
    dl.VtxBuffer.push_back(vert(0, 0, 0.5f, 0.5f));
    dl.VtxBuffer.push_back(vert(10, 0, 0.5f, 0.5f));
    dl.VtxBuffer.push_back(vert(0, 10, 0.5f, 0.5f));
    dl.VtxBuffer.push_back(vert(20, 20, 0.1f, 0.1f, IM_COL32(255, 255, 255, 128)));
    dl.VtxBuffer.push_back(vert(30, 20, 0.2f, 0.1f, IM_COL32(255, 255, 255, 128)));
    dl.VtxBuffer.push_back(vert(30, 30, 0.2f, 0.2f, IM_COL32(255, 255, 255, 128)));
    dl.VtxBuffer.push_back(vert(20, 30, 0.1f, 0.2f, IM_COL32(255, 255, 255, 128)));
    for (ImDrawIdx i : {0, 1, 2, 3, 4, 5, 3, 5, 6}) dl.IdxBuffer.push_back(i);
    ImDrawCmd text;
    text.TextureId = font;
    text.ElemCount = 9;
    dl.CmdBuffer.push_back(text);
    for (int i = 0; i < 3; i++) dl.VtxBuffer.push_back(vert(float(i), 0, 0.3f, 0.3f));
    for (ImDrawIdx i : {0, 1, 2}) dl.IdxBuffer.push_back(i);
    ImDrawCmd img;
    img.TextureId = image;
    img.VtxOffset = 7;
    img.IdxOffset = 9;
    img.ElemCount = 3;
    dl.CmdBuffer.push_back(img);

    ImDrawData data;
    data.CmdLists.push_back(&dl);
    AddTextShadows(&data, font, white, ImVec2(2, 2), IM_COL32(0, 0, 0, 200));
    CHECK_EQ(dl.CmdBuffer.Size, 2);
    // The shape, the glyph's two shadow triangles, then the glyph itself.
    CHECK_EQ(dl.CmdBuffer[0].ElemCount, 15u);
    auto at = [&](const ImDrawCmd& c, unsigned i) { return dl.VtxBuffer[c.VtxOffset + dl.IdxBuffer[c.IdxOffset + i]]; };
    CHECK_EQ(at(dl.CmdBuffer[0], 0).pos.x, 0.0f);
    ImDrawVert shadow = at(dl.CmdBuffer[0], 3);
    CHECK_EQ(shadow.pos.x, 22.0f);
    CHECK_EQ(shadow.pos.y, 22.0f);
    CHECK_EQ(shadow.col, IM_COL32(0, 0, 0, 200 * 128 / 255));
    CHECK_EQ(at(dl.CmdBuffer[0], 9).pos.x, 20.0f);  // the glyph, unmoved
    CHECK_EQ(at(dl.CmdBuffer[0], 9).col, IM_COL32(255, 255, 255, 128));
    // The image is left alone.
    CHECK_EQ(dl.CmdBuffer[1].ElemCount, 3u);
    CHECK(dl.CmdBuffer[1].TextureId == image);
    CHECK_EQ(at(dl.CmdBuffer[1], 2).pos.x, 2.0f);
    CHECK_EQ(data.TotalVtxCount, dl.VtxBuffer.Size);
    CHECK_EQ(data.TotalIdxCount, dl.IdxBuffer.Size);

    // Lots of text splits into commands that each stay in 16-bit range.
    ImDrawList big(nullptr);
    const unsigned glyphs = 15000;
    for (unsigned g = 0; g < glyphs; g++) {
        for (int k = 0; k < 4; k++) big.VtxBuffer.push_back(vert(float(k), float(g), 0.1f, 0.1f));
    }
    ImDrawCmd all;
    all.TextureId = font;
    unsigned base = 0;
    for (unsigned g = 0; g < glyphs; g++, base += 4) {
        // Each command can only reach 65535 vertices from its offset, so
        // the input itself comes in commands.
        if (base + 4 > 65535) {
            big.CmdBuffer.push_back(all);
            all.VtxOffset += base;
            all.IdxOffset = unsigned(big.IdxBuffer.Size);
            all.ElemCount = 0;
            base = 0;
        }
        for (unsigned i : {0u, 1u, 2u, 0u, 2u, 3u}) big.IdxBuffer.push_back(ImDrawIdx(base + i));
        all.ElemCount += 6;
    }
    big.CmdBuffer.push_back(all);
    ImDrawData bigData;
    bigData.CmdLists.push_back(&big);
    AddTextShadows(&bigData, font, white, ImVec2(1, 1), IM_COL32(0, 0, 0, 255));
    unsigned elems = 0;
    bool inRange = true;
    for (const ImDrawCmd& c : big.CmdBuffer) {
        elems += c.ElemCount;
        for (unsigned i = 0; i < c.ElemCount; i++)
            if (c.VtxOffset + big.IdxBuffer[c.IdxOffset + i] >= unsigned(big.VtxBuffer.Size))
                inRange = false;
    }
    CHECK(big.CmdBuffer.Size > 2);
    CHECK_EQ(elems, glyphs * 12);
    CHECK(inRange);

    std::tm t{};
    t.tm_hour = 16, t.tm_min = 52, t.tm_sec = 10, t.tm_wday = 1, t.tm_mday = 12, t.tm_mon = 9;
    CHECK(RetroClock(t) == std::make_pair(std::string("4:52:10 PM"), std::string("MON 12 OCT")));
    t.tm_hour = 0, t.tm_min = 5, t.tm_sec = 0;
    CHECK_EQ(RetroClock(t).first, std::string("12:05:00 AM"));
    t.tm_hour = 12;
    CHECK_EQ(RetroClock(t).first, std::string("12:05:00 PM"));
    t.tm_hour = 9, t.tm_wday = 6, t.tm_mday = 21, t.tm_mon = 10;
    CHECK(PlainClock(t) == std::make_pair(std::string("09:05"), std::string("Sat 21 Nov")));
}

static void testTemporaryEvents() {
    Model m;
    Event lasting = ParseEvent(nlohmann::json::parse(R"({"id": 1, "title": "TD", "time": "2026-10-14T10:00:00Z"})"));
    Event brief = ParseEvent(nlohmann::json::parse(
        R"({"id": 2, "title": "Logged", "quiet": true, "time": "2026-10-14T10:00:00Z", "expires": "2026-10-14T10:02:00Z"})"));
    CHECK_EQ(brief.expires - brief.time, int64_t(120));
    CHECK(m.AddEvent(lasting));
    CHECK(m.AddEvent(brief));
    CHECK(!m.AddEvent(brief));  // the same one again
    CHECK_EQ(m.Events().size(), size_t(1));  // not in Recent
    CHECK_EQ(m.Temporary().size(), size_t(1));
    CHECK_EQ(m.LastEventID(), int64_t(2));
    m.DropExpired(brief.expires - 1);
    CHECK_EQ(m.Temporary().size(), size_t(1));
    m.DropExpired(brief.expires);
    CHECK(m.Temporary().empty());
    // Cleared by hand, it doesn't come back with the history.
    Event again = brief;
    again.id = 3;
    m.AddEvent(again);
    m.Clear(3);
    CHECK(m.Temporary().empty());
    CHECK(!m.AddEvent(again));
}

static void testUpload() {
    Snapshot s = ParseSnapshot(nlohmann::json::parse(
        R"({"monitor":"farming","blocks":[],"upload":{"path":"%USERPROFILE%\\x.properties","prefixes":["a.","b."]}})"));
    CHECK_EQ(s.uploadPath, std::string("%USERPROFILE%\\x.properties"));
    CHECK_EQ(s.uploadPrefixes.size(), size_t(2));
    CHECK(ParseSnapshot(nlohmann::json::parse(R"({"monitor":"x","blocks":[]})")).uploadPath.empty());
    CHECK_EQ(KeepLines("a.1=2\r\nc.3=4\nb.5=6\n\na.7", s.uploadPrefixes), std::string("a.1=2\nb.5=6\na.7"));
    CHECK_EQ(KeepLines("x\r\ny", {}), std::string("x\ny"));
}

static void testUploadAllowed() {
    const std::string root = "C:\\Users\\seven\\.runelite";
    const std::vector<std::string> pre = {"timetracking."};
    CHECK(UploadAllowed("C:\\Users\\seven\\.runelite\\profiles2\\main-1.properties", root, pre));
    CHECK(UploadAllowed("c:\\users\\SEVEN\\.RuneLite\\settings.PROPERTIES", root + "\\", pre));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.runelite\\profiles2\\main-1.properties", root, {}));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.runelite\\profiles2\\main-1.properties", root, {""}));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.ssh\\id_ed25519", root, pre));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.runelite\\..\\.ssh\\x.properties", root, pre));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.runelite-evil\\x.properties", root, pre));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.runelite\\logs\\client.log", root, pre));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.runelite\\x.properties:secret", root, pre));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.runelite\\a/../x.properties", root, pre));
    CHECK(!UploadAllowed("\\\\wsl.localhost\\Ubuntu\\root\\.ssh\\id.properties", root, pre));
    CHECK(!UploadAllowed("C:\\Users\\seven\\.runelite\\.properties", root, pre));
}

static void testStaleEvents() {
    Model m;
    Event kept = ParseEvent(nlohmann::json::parse(R"({"id": 1, "title": "Pet", "time": "2026-10-14T10:00:00Z"})"));
    Event rain = ParseEvent(nlohmann::json::parse(
        R"({"id": 2, "title": "Rain", "time": "2026-10-14T10:00:00Z", "until": "2026-10-14T11:00:00Z"})"));
    CHECK_EQ(rain.until - rain.time, int64_t(3600));
    CHECK_EQ(rain.updated, int64_t(0));
    CHECK_EQ(ParseEvent(nlohmann::json::parse(R"({"id": 3, "updated": "2026-10-14T10:30:00Z"})")).updated,
             ParseTime("2026-10-14T10:30:00Z"));
    CHECK(m.AddEvent(kept));
    CHECK(m.AddEvent(rain));
    CHECK_EQ(m.Events().size(), size_t(2));  // in Recent, not temporary
    CHECK(m.Temporary().empty());
    m.DropExpired(rain.until - 1);
    CHECK_EQ(m.Events().size(), size_t(2));
    m.DropExpired(rain.until);
    CHECK_EQ(m.Events().size(), size_t(1));
    CHECK_EQ(m.Events().front().title, std::string("Pet"));
}

static void testGrab() {
    // A table cell with a local app's button.
    Snapshot s = ParseSnapshot(nlohmann::json::parse(R"({"monitor":"letterboxd","blocks":[{"type":"table","columns":[{"title":"Film"},{"title":""}],
        "rows":[[{"text":"Fish Tank","url":"https://letterboxd.com/film/fish-tank/"},{"text":"","local":{"app":"watchgrab","arg":"fish-tank"}}]]}]})"));
    CHECK_EQ(s.blocks.size(), size_t(1));
    if (!s.blocks.empty()) {
        const Cell& c = s.blocks[0].rows[0][1];
        CHECK_EQ(c.localApp, std::string("watchgrab"));
        CHECK_EQ(c.localArg, std::string("fish-tank"));
        CHECK(s.blocks[0].rows[0][0].localApp.empty());
    }

    // A table cell with a button that sends the monitor an action.
    Snapshot e = ParseSnapshot(nlohmann::json::parse(R"({"monitor":"ebay","blocks":[{"type":"table","columns":[{"title":"Listing"},{"title":""}],
        "rows":[[{"text":"Wipeout"},{"text":"","action":{"type":"ignore","id":"v1|1|0","label":"Ignore Wipeout from now on"}}]]}]})"));
    if (!e.blocks.empty()) {
        const Cell& c = e.blocks[0].rows[0][1];
        CHECK_EQ(c.actionType, std::string("ignore"));
        CHECK_EQ(c.actionId, std::string("v1|1|0"));
        CHECK_EQ(c.actionLabel, std::string("Ignore Wipeout from now on"));
        CHECK(e.blocks[0].rows[0][0].actionType.empty());
        CHECK(c.actionIcon.empty());
    }
    Snapshot hide = ParseSnapshot(nlohmann::json::parse(R"({"monitor":"ebay","blocks":[{"type":"table","columns":[{"title":""}],
        "rows":[[{"text":"","action":{"type":"hide","id":"v1|2|0","label":"Hide this listing","icon":"delete"}}]]}]})"));
    if (!hide.blocks.empty()) CHECK_EQ(hide.blocks[0].rows[0][0].actionIcon, std::string("delete"));

    // A table cell with a drop-down.
    Snapshot ai = ParseSnapshot(nlohmann::json::parse(R"({"monitor":"ai","blocks":[{"type":"table","columns":[{"title":"Monitor"},{"title":"Uses"}],
        "rows":[[{"text":"Mail"},{"text":"Gemini","choice":{"action":"choose","id":"mail/provider","value":"gemini","hint":"Who Mail asks",
        "options":[{"label":"Gemini","value":"gemini"},{"label":"Claude","value":"claude"}]}}]]}]})"));
    if (!ai.blocks.empty()) {
        const Cell& c = ai.blocks[0].rows[0][1];
        CHECK(c.HasChoice());
        CHECK_EQ(c.choice.action, std::string("choose"));
        CHECK_EQ(c.choice.id, std::string("mail/provider"));
        CHECK_EQ(c.choice.value, std::string("gemini"));
        CHECK_EQ(c.choice.hint, std::string("Who Mail asks"));
        CHECK_EQ(c.choice.options.size(), size_t(2));
        if (c.choice.options.size() == 2) CHECK_EQ(c.choice.options[1].label, std::string("Claude"));
        CHECK(!ai.blocks[0].rows[0][0].HasChoice());
    }

    // A table cell with a text box, in a panel's settings.
    Snapshot ge = ParseSnapshot(nlohmann::json::parse(R"({"monitor":"geprices","blocks":[],
        "settings":[{"type":"table","columns":[{"title":"Item"},{"title":"Alert at"}],
        "rows":[[{"text":"Ascension crossbows"},{"text":"<150m","input":{"action":"target","id":"34681","value":"<150m","hint":"e.g. 150m"}}]]}]})"));
    CHECK_EQ(ge.settings.size(), size_t(1));
    if (!ge.settings.empty()) {
        const Cell& c = ge.settings[0].rows[0][1];
        CHECK(c.HasInput());
        CHECK_EQ(c.input.action, std::string("target"));
        CHECK_EQ(c.input.id, std::string("34681"));
        CHECK_EQ(c.input.value, std::string("<150m"));
        CHECK_EQ(c.input.hint, std::string("e.g. 150m"));
        CHECK(!ge.settings[0].rows[0][0].HasInput());
    }
    CHECK(ai.settings.empty());

    auto st = ParseWatchgrabState(R"({"started":"2026-10-14T21:22:48Z","films":{
        "fish-tank":{"name":"Fish Tank","old":true,"status":"grabbed","torrent":"Fish Tank 2009 1080p BluRay-hallowed"},
        "pi":{"name":"Pi","status":"have"},
        "obscure":{"name":"Obscure","status":"none"},
        "plain":{"name":"Plain","old":true}}})");
    CHECK_EQ(st.size(), size_t(3));
    CHECK(st["fish-tank"].kind == GrabState::Grabbed);
    CHECK_EQ(st["fish-tank"].message, std::string("Added Fish Tank 2009 1080p BluRay-hallowed"));
    CHECK(st["pi"].kind == GrabState::Have);
    CHECK(st["obscure"].kind == GrabState::NoRelease);
    CHECK(!st.count("plain"));
    CHECK(ParseWatchgrabState("not json").empty());

    GrabState r = ParseGrabResult("{\"slug\":\"a\",\"status\":\"grabbed\",\"message\":\"Added X (10.9 GB, freeleech)\"}\r\n");
    CHECK(r.kind == GrabState::Grabbed);
    CHECK_EQ(r.message, std::string("Added X (10.9 GB, freeleech)"));
    r = ParseGrabResult("{\"slug\":\"a\",\"status\":\"error\",\"message\":\"404\"}\nwatchgrab: 404\n");
    CHECK(r.kind == GrabState::Failed);
    CHECK_EQ(r.message, std::string("404"));
    CHECK(ParseGrabResult("").kind == GrabState::Failed);
    CHECK(ParseGrabResult("{\"status\":\"would\"}").kind == GrabState::Failed);

    CHECK(ViewGrab({}).clickable);
    CHECK(ViewGrab({}).icon == GrabView::Download);
    CHECK(!ViewGrab({GrabState::Running, ""}).clickable);
    CHECK(!ViewGrab({GrabState::Grabbed, "Added X"}).clickable);
    CHECK(ViewGrab({GrabState::Grabbed, "Added X"}).tone == Tone::Good);
    CHECK(ViewGrab({GrabState::NoRelease, "No release"}).clickable);
    CHECK(ViewGrab({GrabState::Failed, "Not enough space"}).clickable);
    CHECK_EQ(ViewGrab({GrabState::Failed, "Not enough space"}).tooltip, std::string("Not enough space. Click to try again."));
}

static void testSky() {
    Place london{51.5, -0.12};
    auto near = [](int64_t a, int64_t b, int64_t within) { return std::llabs(a - b) <= within; };
    // 21 June 2024: sunrise 03:43 UTC, sunset 20:21 UTC.
    int64_t midsummer = 1718928000;
    Crossings sun = SunCrossings(midsummer, midsummer + 86400, london);
    CHECK(near(sun.rise, midsummer + 3 * 3600 + 43 * 60, 120));
    CHECK(near(sun.set, midsummer + 20 * 3600 + 21 * 60, 120));
    // Noon at the equinox: due south, 90 - 51.5 degrees up.
    Position noon = SunPosition(1710892800 + 12 * 3600 + 10 * 60, london);
    CHECK(std::abs(noon.altitude - 38.5) < 1);
    CHECK(std::abs(noon.azimuth - 180) < 3);
    Position morning = SunPosition(midsummer + 6 * 3600, london);
    CHECK(morning.azimuth > 60 && morning.azimuth < 100 && morning.altitude > 10);
    CHECK(SunPosition(midsummer, london).altitude < 0);
    // Above the Arctic circle at midsummer it doesn't set.
    Crossings arctic = SunCrossings(midsummer, midsummer + 86400, Place{78, 15});
    CHECK_EQ(arctic.rise, int64_t(0));
    CHECK_EQ(arctic.set, int64_t(0));

    // Full moon 23 April 2024 23:49 UTC; new moon 8 April 2024 18:21 UTC.
    Moon full = MoonPhase(1713830400 + 23 * 3600 + 49 * 60);
    CHECK(full.lit > 0.99);
    CHECK(std::abs(full.phase - 0.5) < 0.02);
    CHECK_EQ(std::string(PhaseName(full.phase)), std::string("Full moon"));
    Moon fresh = MoonPhase(1712534400 + 18 * 3600 + 21 * 60);
    CHECK(fresh.lit < 0.01);
    CHECK_EQ(std::string(PhaseName(fresh.phase)), std::string("New moon"));
    Moon waxing = MoonPhase(1712534400 + 4 * 86400);
    CHECK_EQ(std::string(PhaseName(waxing.phase)), std::string("Waxing crescent"));
    CHECK_EQ(std::string(PhaseName(MoonPhase(1713830400 + 4 * 86400).phase)), std::string("Waning gibbous"));
    // The moon rises and sets about once a day.
    Crossings moon = MoonCrossings(midsummer, midsummer + 86400, london);
    CHECK(moon.rise != 0 || moon.set != 0);
    if (moon.rise) CHECK(std::abs(MoonPosition(moon.rise, london).altitude + 0.27) < 0.05);

    auto place = ParsePlace(" 51.5, -0.12");
    CHECK(place && place->lat == 51.5 && place->lon == -0.12);
    CHECK(ParsePlace("51.5,-0.12").has_value());
    CHECK(!ParsePlace("").has_value());
    CHECK(!ParsePlace("51.5").has_value());
    CHECK(!ParsePlace("91, 0").has_value());
    CHECK(!ParsePlace("51.5, -0.12 x").has_value());
    CHECK_EQ(FormatPlace(Place{51.5, -0.12}), std::string("51.5000, -0.1200"));
}

// The taskbar's stand-ins: which windows get a line, the tray's callback
// formats, and pins.
static void testNetRate() {
    ks::NetHistory h;
    h.Push(0, 1000, 500);
    CHECK(h.Rates().empty());  // a baseline only
    h.Push(1, 3048, 1524);
    CHECK_EQ(h.Rates().size(), size_t(1));
    CHECK(std::abs(h.Latest().down - 2048) < 1e-9);
    CHECK(std::abs(h.Latest().up - 1024) < 1e-9);
    h.Push(1.1, 9999, 9999);  // too soon: ignored, baseline kept
    CHECK_EQ(h.Rates().size(), size_t(1));
    h.Push(2, 4048, 1524);
    CHECK(std::abs(h.Latest().down - 1000) < 1e-9);
    CHECK(std::abs(h.Latest().up) < 1e-9);
    h.Push(3, 10, 10);  // counters went back: a new baseline
    CHECK_EQ(h.Rates().size(), size_t(2));
    h.Push(4, 1034, 10);
    CHECK(std::abs(h.Latest().down - 1024) < 1e-9);
    CHECK(std::abs(h.Peak() - 2048) < 1e-9);
    for (int i = 0; i < 300; i++) h.Push(5 + i, 2000 + uint64_t(i) * 10, 10);
    CHECK_EQ(h.Rates().size(), ks::NetHistory::kKeep);

    const double mb = ks::kMB;
    CHECK_EQ(ks::FormatRate(0), std::string("0 MB/s"));
    CHECK_EQ(ks::FormatRate(40 * 1024), std::string("0 MB/s"));  // the odd KB doesn't show
    CHECK_EQ(ks::FormatRate(0.1 * mb), std::string("0.1 MB/s"));
    CHECK_EQ(ks::FormatRate(12.34 * mb), std::string("12.3 MB/s"));
    CHECK_EQ(ks::FormatRate(123.4 * mb), std::string("123 MB/s"));

    CHECK_EQ(ks::GraphTop(0), 1 * mb);  // at least 1 MB/s
    CHECK_EQ(ks::GraphTop(1 * mb), 1 * mb);
    CHECK_EQ(ks::GraphTop(1.5 * mb), 2 * mb);
    CHECK_EQ(ks::GraphTop(30 * mb), 50 * mb);
    CHECK_EQ(ks::GraphTop(120 * mb), 200 * mb);

    CHECK(ks::HiddenTrayIcon(true, 100, "ATL:00007FF89E668280", ""));
    CHECK(ks::HiddenTrayIcon(true, 49560, "ATL:00007FF8CE25B210", "Network Flyout"));
    CHECK(!ks::HiddenTrayIcon(true, 1226, "SystemTray_Main", "Battery Meter"));  // Safely Remove stays
    CHECK(!ks::HiddenTrayIcon(false, 100, "ATL:1234", ""));  // an app's own icon
}

static void testShell() {
    ks::WindowTraits plain;
    plain.visible = plain.hasTitle = true;
    CHECK(ks::ShowsOnTaskbar(plain));
    auto with = [&](auto f) {
        ks::WindowTraits t = plain;
        f(t);
        return ks::ShowsOnTaskbar(t);
    };
    CHECK(!with([](auto& t) { t.visible = false; }));
    CHECK(!with([](auto& t) { t.cloaked = true; }));
    CHECK(!with([](auto& t) { t.hasTitle = false; }));
    CHECK(!with([](auto& t) { t.ours = true; }));
    CHECK(!with([](auto& t) { t.toolWindow = true; }));
    CHECK(!with([](auto& t) { t.owned = true; }));
    CHECK(with([](auto& t) { t.owned = true, t.appWindow = true; }));
    CHECK(with([](auto& t) { t.toolWindow = true, t.appWindow = true; }));
    CHECK(!with([](auto& t) { t.appWindow = true, t.cloaked = true; }));

    // Old-style icons: ID in wParam, message in lParam, nothing after.
    auto up = ks::TrayMessages(0, 7, ks::TrayButton::Left, ks::TrayPress::Up, 100, 200);
    CHECK_EQ(up.size(), size_t(1));
    CHECK_EQ(up[0].wParam, uint64_t(7));
    CHECK_EQ(up[0].lParam, int64_t(0x202));
    auto down = ks::TrayMessages(3, 7, ks::TrayButton::Right, ks::TrayPress::Down, 0, 0);
    CHECK_EQ(down.size(), size_t(2));
    CHECK_EQ(down[0].lParam, int64_t(0x200));
    CHECK_EQ(down[1].lParam, int64_t(0x204));
    // Version 4: message low, ID high, position in wParam, then NIN_SELECT
    // or WM_CONTEXTMENU (as seen from Explorer).
    auto v4 = ks::TrayMessages(4, 2, ks::TrayButton::Left, ks::TrayPress::Up, 0x10fc, 0x0861);
    CHECK_EQ(v4.size(), size_t(2));
    CHECK_EQ(v4[0].lParam, int64_t(0x20202));
    CHECK_EQ(v4[0].wParam, uint64_t(0x086110fc));
    CHECK_EQ(v4[1].lParam, int64_t(0x20400));
    auto v4r = ks::TrayMessages(4, 2, ks::TrayButton::Right, ks::TrayPress::Up, 5, 6);
    CHECK_EQ(v4r[1].lParam, int64_t(0x2007b));
    // Off the left of the main screen, x is negative: kept in 16 bits.
    auto neg = ks::TrayMessages(4, 1, ks::TrayButton::Left, ks::TrayPress::Double, -10, 20);
    CHECK_EQ(neg.size(), size_t(1));
    CHECK_EQ(neg[0].wParam, uint64_t(0x0014fff6));
    CHECK_EQ(neg[0].lParam, int64_t(0x10203));

    CHECK(ks::PinKindOf("explorer") == ks::PinKind::Explorer);
    CHECK(ks::PinKindOf("File Explorer.lnk") == ks::PinKind::Explorer);
    CHECK(ks::PinKindOf("Firefox.lnk") == ks::PinKind::Shortcut);
    CHECK(ks::PinKindOf("Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe!App") == ks::PinKind::AppID);
    CHECK(ks::PinKindOf("Wow!.lnk") == ks::PinKind::Shortcut);
    CHECK_EQ(ks::PinFamily("Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe!App"),
             std::string("Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe"));

    ks::PinWindow ff{"c:\\program files\\mozilla firefox\\firefox.exe", "", "MozillaWindowClass"};
    ks::PinWindow term{"c:\\program files\\windowsapps\\x\\windowsterminal.exe", "Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe",
                       "CASCADIA_HOSTING_WINDOW_CLASS"};
    ks::PinWindow folder{"c:\\windows\\explorer.exe", "", "CabinetWClass"};
    CHECK(ks::PinMatches(ks::PinKind::Shortcut, "c:\\program files\\mozilla firefox\\firefox.exe", ff));
    CHECK(!ks::PinMatches(ks::PinKind::Shortcut, "", ff));
    CHECK(!ks::PinMatches(ks::PinKind::Shortcut, "c:\\other.exe", ff));
    CHECK(ks::PinMatches(ks::PinKind::AppID, "microsoft.windowsterminalpreview_8wekyb3d8bbwe!App", term));
    CHECK(!ks::PinMatches(ks::PinKind::AppID, "Microsoft.WindowsTerminal_8wekyb3d8bbwe!App", term));
    CHECK(!ks::PinMatches(ks::PinKind::AppID, "Microsoft.WindowsTerminal_8wekyb3d8bbwe!App", ff));
    CHECK(ks::IsTerminalApp("Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe!App"));
    CHECK(ks::IsTerminalApp("Microsoft.WindowsTerminal_8wekyb3d8bbwe!App"));
    CHECK(!ks::IsTerminalApp("Microsoft.WindowsCalculator_8wekyb3d8bbwe!App"));
    CHECK(!ks::IsTerminalApp("Microsoft.WindowsTerminal.lnk"));

    // The apps menu's sections.
    std::vector<ks::MenuGroup> groups = {{"System", {"squeak", "cooler"}}, {"Private", {}}, {"Other", {"marble"}}};
    auto secs = ks::MenuSections({"cbwatch", "cooler", "marble", "squeak", "vodwatcher"}, groups, {"cbwatch"}, true);
    CHECK_EQ(secs.size(), size_t(4));
    CHECK_EQ(secs[0].name, std::string("Apps"));
    CHECK_EQ(secs[0].apps.size(), size_t(1));  // vodwatcher
    CHECK_EQ(secs[1].apps[0], std::string("squeak"));  // the group's own order
    CHECK_EQ(secs[2].name, std::string("Private"));
    CHECK_EQ(secs[2].apps[0], std::string("cbwatch"));
    CHECK_EQ(secs[3].name, std::string("Other"));
    // Without a Private group, private apps go last; with nothing else,
    // the loose apps have no heading.
    auto privLast = ks::MenuSections({"cbwatch", "marble"}, {{"Other", {"marble"}}}, {"cbwatch"}, false);
    CHECK_EQ(privLast.back().name, std::string("Private"));
    auto onlyLoose = ks::MenuSections({"a", "b"}, {}, {}, false);
    CHECK_EQ(onlyLoose.size(), size_t(1));
    CHECK_EQ(onlyLoose[0].name, std::string(""));
    CHECK(ks::PinMatches(ks::PinKind::Explorer, "", folder));
    CHECK(!ks::PinMatches(ks::PinKind::Explorer, "", ff));

    std::map<uintptr_t, double> last{{1, 10}, {2, 30}, {3, 20}};
    CHECK_EQ(ks::PinTarget({}, 0, last), uintptr_t(0));
    CHECK_EQ(ks::PinTarget({1, 2, 3}, 0, last), uintptr_t(2));  // none in front: the one used last
    CHECK_EQ(ks::PinTarget({1, 2, 3}, 2, last), uintptr_t(3));  // in front: the next along
    CHECK_EQ(ks::PinTarget({1, 2, 3}, 3, last), uintptr_t(1));  // ... round to the first
    CHECK_EQ(ks::PinTarget({4}, 4, last), uintptr_t(0));        // the only one, in front: minimise
    CHECK_EQ(ks::PinTarget({4, 5}, 0, {}), uintptr_t(4));       // never active: the first
}

static void testGames() {
    // Steam's library list and a game's manifest, as on the PC.
    const char* folders = R"("libraryfolders"
{
	"0"
	{
		"path"		"C:\\Program Files (x86)\\Steam"
		"apps"
		{
			"228980"		"147871673"
		}
	}
	"1"
	{
		"path"		"G:\\SteamLibrary\\"
	}
})";
    auto libs = SteamLibraries(folders);
    CHECK_EQ(libs.size(), size_t(2));
    if (libs.size() == 2) {
        CHECK_EQ(libs[0], std::string("C:\\Program Files (x86)\\Steam"));
        CHECK_EQ(libs[1], std::string("G:\\SteamLibrary"));
    }
    const char* acf = R"("AppState"
{
	"appid"		"24810"
	"name"		"Command & Conquer 3: Kane's Wrath™"
	"StateFlags"		"4"
	"installdir"		"Command & Conquer 3 Kane's Wrath"
	"LastPlayed"		"1763500000"
	// a comment
})";
    Game g;
    CHECK(SteamGame(acf, "G:\\SteamLibrary", g));
    CHECK_EQ(g.id, std::string("24810"));
    CHECK_EQ(g.dir, std::string("g:\\steamlibrary\\steamapps\\common\\command & conquer 3 kane's wrath"));
    CHECK_EQ(g.open, std::string("steam://rungameid/24810"));
    CHECK_EQ(g.lastPlayed, int64_t(1763500000));
    std::string redist = R"("AppState" { "appid" "228980" "name" "Steamworks Common Redistributables" "StateFlags" "4" "installdir" "Steamworks Shared" })";
    CHECK(!SteamGame(redist, "C:\\Steam", g));
    std::string updating = R"("AppState" { "appid" "1" "name" "Half" "StateFlags" "6" "installdir" "Half" })";
    CHECK(SteamGame(updating, "C:\\Steam", g));
    std::string downloading = R"("AppState" { "appid" "1" "name" "Half" "StateFlags" "1026" "installdir" "Half" })";
    CHECK(!SteamGame(downloading, "C:\\Steam", g));

    // Epic's manifest.
    const char* item = R"({"bIsIncompleteInstall": false, "LaunchExecutable": "Overcooked2.exe",
        "AppCategories": ["public", "games", "applications"], "DisplayName": "Overcooked! 2",
        "InstallLocation": "C:\\Program Files\\Epic Games\\Overcooked2",
        "CatalogNamespace": "ns", "CatalogItemId": "item", "AppName": "Potoo", "MainGameAppName": "Potoo"})";
    CHECK(EpicGame(item, g));
    CHECK_EQ(g.name, std::string("Overcooked! 2"));
    CHECK_EQ(g.dir, std::string("c:\\program files\\epic games\\overcooked2"));
    CHECK_EQ(g.open, std::string("com.epicgames.launcher://apps/ns%3Aitem%3APotoo?action=launch&silent=true"));
    CHECK_EQ(g.icon, std::string("C:\\Program Files\\Epic Games\\Overcooked2\\Overcooked2.exe"));
    std::string dlc = std::string(item);
    dlc.replace(dlc.find("\"MainGameAppName\": \"Potoo\""), 26, "\"MainGameAppName\": \"Other\"");
    CHECK(!EpicGame(dlc, g));
    CHECK(!EpicGame(R"({"AppName": "UE_5.4", "DisplayName": "Unreal Engine", "InstallLocation": "C:\\UE", "AppCategories": ["engines"]})", g));
    CHECK(!EpicGame("not json", g));

    CHECK_EQ(EAOffer({"dlc-Origin.SFT.50.0001523", "base-Origin.SFT.50.0001514"}), std::string("Origin.SFT.50.0001514"));
    CHECK_EQ(EAOffer({"dlc-x"}), std::string(""));

    // A-Z, ignoring "The " and case, with the trademark sign gone and a
    // game in two stores listed once (the first store's).
    std::vector<Game> games(4);
    games[0].name = "Worms Armageddon", games[0].store = GameStore::Steam;
    games[1].name = "The Witcher 3: Wild Hunt";
    games[2].name = "Battlefield™ 6";
    games[3].name = "worms armageddon", games[3].store = GameStore::GOG;
    SortGames(games);
    CHECK_EQ(games.size(), size_t(3));
    if (games.size() == 3) {
        CHECK_EQ(games[0].name, std::string("Battlefield 6"));
        CHECK_EQ(games[1].name, std::string("The Witcher 3: Wild Hunt"));
        CHECK(games[2].store == GameStore::Steam);
    }

    // Most played first: days seen running in the last 90 (the store's
    // last played day counting too), then the most recent, then A-Z.
    {
        int today = 20000;
        std::vector<Game> gs(5);
        const char* names[] = {"Alpha", "Bravo", "Charlie", "Delta", "Echo"};
        for (int i = 0; i < 5; i++) gs[i].name = gs[i].found = names[i];
        PlayDays plays;
        CHECK(AddPlayDay(plays, "Charlie", today - 2));
        CHECK(AddPlayDay(plays, "Charlie", today));
        CHECK(!AddPlayDay(plays, "Charlie", today));
        AddPlayDay(plays, "Delta", today - 10);
        gs[1].lastPlayed = int64_t(today - 5) * 86400 + 3600;  // Bravo, from Steam
        gs[1].found = "Bravo";
        plays["Echo"] = {today - 400, today - 399};  // long ago: not counted, but more recent than never
        SortGamesByUse(gs, plays, today);
        CHECK_EQ(gs[0].name, std::string("Charlie"));  // 2 days
        CHECK_EQ(gs[1].name, std::string("Bravo"));    // 1 day, 5 days ago
        CHECK_EQ(gs[2].name, std::string("Delta"));    // 1 day, 10 days ago
        CHECK_EQ(gs[3].name, std::string("Echo"));     // none lately
        CHECK_EQ(gs[4].name, std::string("Alpha"));    // never
        AddPlayDay(plays, "Echo", today);
        CHECK_EQ(plays["Echo"].size(), size_t(1));  // a year old dropped
    }

    // Games in a folder of their own, as on E: and G:.
    CHECK_EQ(FolderGameName("Space.Warlord.Baby.Trading.Simulator.Build.22021334"),
             std::string("Space Warlord Baby Trading Simulator"));
    CHECK_EQ(FolderGameName("Worms.Armageddon.v3.8-SiMPLEX"), std::string("Worms Armageddon"));
    CHECK_EQ(FolderGameName("ENDLESS Legend 2"), std::string("ENDLESS Legend 2"));
    CHECK_EQ(FolderGameName("DW3CE_RE"), std::string("DW3CE RE"));
    auto pick = [](const char* folder, std::vector<ExeFile> exes) {
        int i = PickGameExe(folder, exes);
        return i < 0 ? std::string() : exes[i].path;
    };
    CHECK_EQ(pick("Age of Wonders 4 The Silver Seas",
                  {{"launcher-se\\Paradox Launcher.exe", 205545592, 1}, {"ResourceED.exe", 55395840, 0},
                   {"LevelEd.exe", 55131648, 0}, {"ResourceBrowser.exe", 53898752, 0}, {"AOW4.exe", 41673288, 0},
                   {"CLog_UI.exe", 3000000, 0}}),
             std::string("AOW4.exe"));
    CHECK_EQ(pick("Madden NFL 27", {{"Madden27_Trial.exe", 253783952, 0}, {"Madden27.exe", 253777296, 0},
                                    {"__Installer\\EAAntiCheat\\EAAntiCheat.Installer.exe", 251200248, 2},
                                    {"cracktroa.exe", 900000, 0}}),
             std::string("Madden27.exe"));
    CHECK_EQ(pick("Slay The Spire", {{"Slay The Spire\\Win64\\SlayTheSpire.exe", 372736, 2},
                                     {"Slay The Spire\\Win32\\SlayTheSpire.exe", 44544, 2}}),
             std::string("Slay The Spire\\Win64\\SlayTheSpire.exe"));
    CHECK_EQ(pick("ENDLESS Legend 2", {{"unins000.exe", 1567089, 0}, {"crashpad_handler.exe", 962048, 0},
                                       {"Endless Legend 2.exe", 667648, 0}}),
             std::string("Endless Legend 2.exe"));
    CHECK_EQ(pick("Bloodstained", {{"Bloodstained.exe", 900000, 0}}), std::string("Bloodstained.exe"));
    CHECK_EQ(pick("Worms.Armageddon.v3.8-SiMPLEX", {{"unarc.exe", 214016, 0}, {"SIMPLEX.EXE", 143872, 0}}), std::string());
    CHECK_EQ(pick("ComfyUI_windows_portable", {{"python_embeded\\Scripts\\normalizer.exe", 108355, 2}}), std::string());

    std::vector<Game> named(2);
    named[0].name = "DW3CE RE";
    named[1].name = "Battlefield™ 6";
    RenameGames(named, {{"DW3CE RE", "Dynasty Warriors 3 Remaster"}, {"Battlefield 6", ""}});
    CHECK_EQ(named[0].name, std::string("Dynasty Warriors 3 Remaster"));
    CHECK_EQ(named[0].found, std::string("DW3CE RE"));
    CHECK_EQ(named[1].name, std::string("Battlefield 6"));

    Game w;
    w.dir = "g:\\worms armageddon";
    CHECK(GameOwns(w, "g:\\worms armageddon\\wa.exe", ""));
    CHECK(!GameOwns(w, "g:\\worms armageddon 2\\wa.exe", ""));
    CHECK(!GameOwns(w, "g:\\worms armageddon", ""));
    Game x;
    x.dir = "c:\\program files\\windowsapps\\q";
    x.family = "Devolver.Q_6kzv";
    CHECK(GameOwns(x, "", "Devolver.Q_6kzv"));
    CHECK(!GameOwns(x, "c:\\program files\\windowsapps\\q\\q.exe", ""));
}

static void testWinKey() {
    KeyState none, lwin, ctrl, ctrlShift;
    lwin.lwin = true;
    ctrl.ctrl = true;
    ctrlShift.ctrl = ctrlShift.shift = true;
    // A tap opens the launcher, its release held back behind the mask.
    {
        WinKeyTracker t;
        KeyAction a = t.Key(vk::LWin, true, none);
        CHECK(!a.swallow && !a.open);
        a = t.Key(vk::LWin, true, lwin);  // auto-repeat
        CHECK(!a.swallow && !a.open);
        a = t.Key(vk::LWin, false, lwin);
        CHECK(a.swallow && a.maskThenRelease && a.open);
    }
    // Win+E, Win+Shift+S and Win+D are left to Windows.
    {
        WinKeyTracker t;
        t.Key(vk::LWin, true, none);
        CHECK(!t.Key('E', true, lwin).swallow);
        CHECK(!t.Key('E', false, lwin).swallow);
        KeyAction a = t.Key(vk::LWin, false, lwin);
        CHECK(!a.swallow && !a.open);
        KeyState rwin;
        rwin.rwin = true;
        t.Key(vk::RWin, true, none);
        CHECK(t.Key(vk::RWin, false, rwin).open);
        t.Key(vk::LWin, true, none);
        t.Key(0xA0, true, lwin);  // Shift
        t.Key('S', true, lwin);
        t.Key('S', false, lwin);
        t.Key(0xA0, false, lwin);
        CHECK(!t.Key(vk::LWin, false, lwin).open);
    }
    // Both Win keys: only the last release counts, as a combo.
    {
        WinKeyTracker t;
        KeyState both;
        both.lwin = both.rwin = true;
        t.Key(vk::LWin, true, none);
        t.Key(vk::RWin, true, lwin);
        CHECK(!t.Key(vk::RWin, false, both).open);
        CHECK(!t.Key(vk::LWin, false, lwin).open);
    }
    // A release without its press (held when the hook started) is let be.
    {
        WinKeyTracker t;
        CHECK(!t.Key(vk::LWin, false, lwin).swallow);
    }
    // Win+L: the releases go to the lock screen. After unlocking, a tap
    // still opens the launcher (and Start stays shut).
    {
        WinKeyTracker t;
        t.Key(vk::LWin, true, none);
        t.Key(vk::L, true, lwin);
        KeyAction a = t.Key(vk::LWin, true, none);
        a = t.Key(vk::LWin, false, lwin);
        CHECK(a.open && a.swallow);
    }
    // A lost release from something else (Ctrl+Alt+Del, UAC): the
    // keyboard says Win is up, so the next tap starts clean.
    {
        WinKeyTracker t;
        t.Key(vk::LWin, true, none);
        t.Key('X', true, lwin);  // a combo, then the release went missing
        CHECK(t.Key(vk::LWin, true, none).open == false);
        CHECK(t.Key(vk::LWin, false, lwin).open);
    }
    // Ctrl+Esc opens it, Esc's up is held back too; Ctrl+Shift+Esc is Task
    // Manager's, and plain Esc is no one's business.
    {
        WinKeyTracker t;
        CHECK(!t.Key(vk::Escape, true, none).swallow);
        CHECK(!t.Key(vk::Escape, false, none).swallow);
        KeyAction a = t.Key(vk::Escape, true, ctrl);
        CHECK(a.swallow && a.open && !a.maskThenRelease);
        a = t.Key(vk::Escape, true, ctrl);  // repeat
        CHECK(a.swallow && !a.open);
        a = t.Key(vk::Escape, true, none);  // repeats after Ctrl's let go
        CHECK(a.swallow && !a.open);
        CHECK(t.Key(vk::Escape, false, none).swallow);
        CHECK(!t.Key(vk::Escape, true, ctrlShift).swallow);
        CHECK(!t.Key(vk::Escape, false, ctrlShift).swallow);
        CHECK(!t.Key(vk::Escape, true, none).open);
    }
}

static LaunchItem item(const std::string& key, const std::string& name, LaunchKind kind, const std::string& exe = "",
                       const std::string& family = "") {
    LaunchItem it;
    it.key = key;
    it.name = name;
    it.kind = kind;
    it.exe = exe;
    it.family = family;
    return it;
}

static void testLaunchItems() {
    CHECK(IsAppTarget("Microsoft.WindowsCalculator_8wekyb3d8bbwe!App", ""));
    CHECK(IsAppTarget("Microsoft.Office.WINWORD.EXE.15", "C:\\Program Files\\Microsoft Office\\WINWORD.EXE"));
    CHECK(IsAppTarget("{6D809377-6AF0-444B-8957-A3773F02200E}\\Mozilla Firefox\\firefox.exe", ""));
    CHECK(IsAppTarget("x", "C:\\Windows\\system32\\compmgmt.msc"));
    CHECK(!IsAppTarget("https://www.example.com/", ""));
    CHECK(!IsAppTarget("x", "steam://rungameid/570"));
    CHECK(!IsAppTarget("{GUID}\\Foo\\readme.txt", ""));
    CHECK(!IsAppTarget("x", "C:\\Program Files\\Foo\\manual.pdf"));
    CHECK(!IsAppTarget("x", "C:\\Program Files\\Foo"));  // a folder
    CHECK(!IsAppTarget("x", "C:\\Windows\\hh.exe"));     // the help viewer, for a manual
    CHECK(IsJunkName("Python 3.10 Manuals (64-bit)"));
    CHECK(IsJunkName("Uninstall Foo"));
    CHECK(IsJunkName("Foo Licence"));
    CHECK(!IsJunkName("Revo Uninstaller"));
    CHECK(!IsJunkName("Bulk Crap Uninstaller"));
    CHECK(!IsJunkName("Website Watcher Pro"));
    CHECK(IsUninstaller("C:\\Program Files\\Foo\\unins000.exe", ""));
    CHECK(IsUninstaller("C:\\Windows\\System32\\msiexec.exe", "/x {1234}"));
    CHECK(IsUninstaller("C:\\Foo\\Update.exe", "--uninstall"));
    CHECK(!IsUninstaller("C:\\Program Files\\Revo\\RevoUnin.exe", ""));
    CHECK(NormalName("\xE6\x97\xA5\xE6\x9C\xAC").empty());
    // A private app's Start entry goes with it, by the exe it shares.
    {
        LaunchItem cb = item("aumid:cbwatch", "cbwatch", LaunchKind::Shell, "c:\\p\\cbwatch\\cbwatch.exe");
        cb.aliases = {"exe:c:\\p\\cbwatch\\cbwatch.exe"};
        CHECK(MergeLaunchItems({cb}, {"exe:c:\\p\\cbwatch\\cbwatch.exe"}).empty());
    }
    CHECK(IsJunkName("Uninstall Foo"));
    CHECK(IsJunkName("Foo Website"));
    CHECK(IsJunkName("Read Me"));
    CHECK(!IsJunkName("Firefox"));
    CHECK(IsHostExe("c:\\windows\\system32\\mmc.exe"));
    CHECK(!IsHostExe("c:\\program files\\mozilla firefox\\firefox.exe"));
    CHECK_EQ(NormalName("Notepad++ (64-bit)"), std::string("notepad64bit"));

    std::vector<LaunchItem> in;
    in.push_back(item("aumid:308046B0AF4A39CB", "Firefox", LaunchKind::Shell, "c:\\program files\\mozilla firefox\\firefox.exe"));
    in.push_back(item("aumid:Firefox Private", "Firefox Private Browsing", LaunchKind::Shell,
                      "c:\\program files\\mozilla firefox\\firefox.exe"));
    in.push_back(item("exe:c:\\program files\\mozilla firefox\\firefox.exe", "Firefox", LaunchKind::Pin,
                      "c:\\program files\\mozilla firefox\\firefox.exe"));
    in.push_back(item("aumid:a", "Computer Management", LaunchKind::Shell, "c:\\windows\\system32\\mmc.exe"));
    in.push_back(item("aumid:b", "Event Viewer", LaunchKind::Shell, "c:\\windows\\system32\\mmc.exe"));
    in.push_back(item("aumid:Fam_1!App", "Calculator", LaunchKind::Shell, "", "Fam_1"));
    in.push_back(item("aumid:Fam_1!Other", "Calculator Extra", LaunchKind::Shell, "", "Fam_1"));
    LaunchItem game = item("game:Hades", "Hades", LaunchKind::Game);
    game.dir = "e:\\steam\\steamapps\\common\\hades";
    in.push_back(game);
    in.push_back(item("aumid:hades", "Hades Launcher", LaunchKind::Shell, "e:\\steam\\steamapps\\common\\hades\\x64\\hades.exe"));
    in.push_back(item("aumid:disky", "disky", LaunchKind::Shell, "c:\\users\\me\\appdata\\local\\programs\\disky\\disky.exe"));
    in.push_back(item("exe:c:\\users\\me\\appdata\\local\\programs\\disky\\disky.exe", "disky", LaunchKind::App,
                      "c:\\users\\me\\appdata\\local\\programs\\disky\\disky.exe"));
    in.push_back(item("aumid:hidden", "Hidden App", LaunchKind::Shell));
    auto out = MergeLaunchItems(in, {"aumid:hidden"});
    std::vector<std::string> names;
    for (const auto& it : out) names.push_back(it.name);
    std::vector<std::string> want = {"Calculator", "Calculator Extra", "Computer Management", "disky", "Event Viewer",
                                     "Firefox", "Firefox Private Browsing", "Hades"};
    CHECK(names == want);
    for (const auto& it : out) {
        if (it.name == "Firefox") {
            CHECK(it.kind == LaunchKind::Pin);
            CHECK(ItemNamed(it, "aumid:308046B0AF4A39CB"));
            CHECK(!ItemNamed(it, "aumid:Firefox Private"));
        }
        if (it.name == "Hades") CHECK(ItemNamed(it, "aumid:hades"));
        if (it.name == "disky") CHECK(it.kind == LaunchKind::App && ItemNamed(it, "aumid:disky"));
    }
    // Names with no letters or digits never merge.
    {
        auto two = MergeLaunchItems({item("aumid:x", "\xE6\x97\xA5", LaunchKind::Pin), item("aumid:y", "\xE6\x9C\xAC", LaunchKind::Shell)}, {});
        CHECK(two.size() == 2);
    }
    // A pin of one app in a package doesn't take in its neighbours.
    {
        LaunchItem pin = item("aumid:Fam_1!App", "Calculator", LaunchKind::Pin, "", "Fam_1");
        pin.appID = "Fam_1!App";
        LaunchItem other = item("aumid:Fam_1!Other", "Graphing", LaunchKind::Shell, "", "Fam_1");
        other.appID = "Fam_1!Other";
        CHECK(MergeLaunchItems({pin, other}, {}).size() == 2);
    }
    // Start entries sharing an exe: those with arguments of their own don't
    // own the program's windows.
    {
        LaunchItem rl = item("aumid:rl", "RuneLite", LaunchKind::Shell, "c:\\rl\\runelite.exe");
        LaunchItem safe = item("aumid:rls", "RuneLite (safe mode)", LaunchKind::Shell, "c:\\rl\\runelite.exe");
        safe.linkArgs = "--safe-mode";
        auto m = MergeLaunchItems({rl, safe}, {});
        CHECK(m.size() == 2 && m[0].ownsWindows && !m[1].ownsWindows);
    }
    // Hidden by an alias hides the merged item.
    out = MergeLaunchItems(in, {"aumid:308046B0AF4A39CB"});
    for (const auto& it : out) CHECK(it.name != "Firefox");
}

static void testMatchScore() {
    CHECK_EQ(MatchScore("Firefox", "firefox"), 100);
    CHECK_EQ(MatchScore("Firefox", "fi"), 80);
    CHECK_EQ(MatchScore("Visual Studio Code", "code"), 78);
    CHECK_EQ(MatchScore("RuneLite", "lite"), 78);
    CHECK_EQ(MatchScore("Visual Studio Code", "vsc"), 50);
    CHECK_EQ(MatchScore("Notepad++", "pad"), 40);
    CHECK_EQ(MatchScore("Thunderbird", "tbd"), 10);
    CHECK_EQ(MatchScore("Thunderbird", "xyz"), 0);
    CHECK_EQ(MatchScore("Thunderbird", "  thun "), 80);

    std::vector<LaunchItem> items = {item("a", "File Explorer", LaunchKind::Shell), item("b", "Firefox", LaunchKind::Pin),
                                     item("c", "Command Prompt", LaunchKind::Shell, "c:\\windows\\system32\\cmd.exe"),
                                     item("d", "Fiddler", LaunchKind::Shell)};
    items.push_back(item("e", "Git CMD", LaunchKind::Shell, "c:\\git\\git-cmd.exe"));
    std::vector<double> bonus = {UseBonus(0.5), UseBonus(3), 0, 0, 0};
    auto r = RankLaunchItems(items, bonus, "fi");
    CHECK(r.size() == 3 && r[0] == 1 && r[1] == 0 && r[2] == 3);
    // "cmd" is Command Prompt's program, though its name only has the
    // letters scattered: that beats Git CMD's word.
    r = RankLaunchItems(items, bonus, "cmd");
    CHECK(r.size() == 2 && r[0] == 2 && r[1] == 4);
    r = RankLaunchItems(items, bonus, "");
    CHECK(r.size() == 5 && r[0] == 1 && r[1] == 0);
    // Much use passes a word's start over a name's start never used.
    std::vector<LaunchItem> code = {item("a", "Code Writer", LaunchKind::Shell), item("b", "Visual Studio Code", LaunchKind::Shell)};
    r = RankLaunchItems(code, {0, UseBonus(5)}, "code");
    CHECK(r.size() == 2 && r[0] == 1);
    CHECK(UseBonus(1000) == 20 && UseBonus(0) == 0);
    CHECK_EQ(NormalQuery("  Fire  Fox "), std::string("fire fox"));
}

static void testUse() {
    int64_t day = 86400, now = 2000000000;
    UseMap uses;
    AddUse(uses, "k", 1, now - 14 * day);
    CHECK(std::fabs(Decayed(uses["k"], now) - 0.5) < 1e-9);
    AddUse(uses, "k", 1, now);
    CHECK(std::fabs(Decayed(uses["k"], now) - 1.5) < 1e-9);
    LaunchItem it = item("k", "K", LaunchKind::Shell);
    it.aliases = {"alias"};
    AddUse(uses, "alias", 2, now);
    CHECK(std::fabs(UseScore(uses, it, now) - 3.5) < 1e-9);
    std::vector<int> plays = {int(now / day)};
    CHECK(UseScore(uses, it, now, &plays) > 4.4);
    AddUse(uses, "old", 1, now - 400 * day);
    PruneUses(uses, now);
    CHECK(uses.count("old") == 0 && uses.count("k") == 1);

    CHECK_EQ(Rot13("{1NP14R77-02R7-4R5Q-O744-2RO1NR5198O7}\\abgrcnq.rkr"),
             std::string("{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\\notepad.exe"));
    std::string data(72, '\0');
    data[4] = 7;  // run 7 times
    // 2026-12-17 00:00 UTC as a FILETIME: (1797465600 + 11644473600) * 1e7
    uint64_t ft = (uint64_t(1797465600) + 11644473600ULL) * 10000000ULL;
    for (int i = 0; i < 8; i++) data[60 + i] = char((ft >> (8 * i)) & 0xFF);
    data[12] = char(0x80);  // focus: 0x36EE80 ms, an hour
    data[13] = char(0xEE);
    data[14] = char(0x36);
    int count = 0;
    int64_t focus = 0, last = 0;
    CHECK(UserAssistRun(data, &count, &focus, &last));
    CHECK_EQ(count, 7);
    CHECK_EQ(focus, int64_t(3600000));
    CHECK_EQ(last, int64_t(1797465600));
    CHECK(!UserAssistRun(std::string(16, '\0'), &count, &focus, &last));
    CHECK(std::fabs(SeedScore(7, 0, last, last) - 3) < 1e-9);
    CHECK(std::fabs(SeedScore(6, 3600000, last, last) - 3) < 1e-9);  // an hour in front counts as a run
    CHECK(SeedScore(0, 0, last, last) == 0);
}

int main() {
    testWinKey();
    testLaunchItems();
    testMatchScore();
    testUse();
    testNetRate();
    testShell();
    testGrab();
    testSky();
    testRetro();
    testCat();
    testCatStyles();
    testGames();
    testTemporaryEvents();
    testStaleEvents();
    testUpload();
    testWeatherIcons();
    testPrivate();
    testParseTime();
    testAgo();
    testParseSnapshot();
    testUseCompact();
    testFitPanels();
    testRelevance();
    testBrief();
    testSpark();
    testSwitchGroup();
    testGpuUtilisation();
    testLocalPanels();
    testMedia();
    testArrange();
    testOled();
    testParseEvent();
    testModel();
    testSse();
    testUploadAllowed();
    if (failures) {
        std::printf("%d failures\n", failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
