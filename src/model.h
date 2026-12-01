// The dashboard's data: snapshots and events as the server sends them, and
// the state built from the stream. Nothing here depends on Windows, so it's
// unit tested on any platform.
#pragma once

#include <cstdint>
#include <deque>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace ks {

enum class Tone { None, Good, Bad, Warn, Muted, Accent, Rain };
enum class Align { Left, Right, Center };
enum class Priority { Low, Normal, High };

// Spark is a chip's small price line: points evenly spaced, then ext
// carrying on dotted after a tick (pre-market or after hours). base, when
// hasBase, is a level drawn faintly (the previous close); faded dims the
// points, whose session is over.
struct Spark {
    std::vector<float> points, ext;
    float base = 0;
    bool hasBase = false;
    Tone tone = Tone::None, extTone = Tone::None;
    bool faded = false;
};

struct Stat {
    std::string label, value, detail;
    Tone tone = Tone::None;
    std::vector<float> series;
    // top fixes the sparkline's scale, e.g. 100 for a percentage; 0 fits
    // it to the series.
    float top = 0;
    bool isPrivate = false;  // a personal figure, e.g. money, hidden on request
    std::string icon;        // a picture by the value, e.g. "rain"
    std::string url;         // opened when the stat is clicked
    std::string open;        // an app to open url with, as for a Cell
    float level = 0;         // 0 to 1, a faint chart behind, e.g. the chance of rain
    bool hasLevel = false;
    // The widest the value and detail can get, e.g. "100%": a summary tile
    // keeps that much room, so figures that change every second don't push
    // the tiles after them about. Empty for no reserve.
    std::string widestValue, widestDetail;
    // In a summary tile: bar draws the value beside a bar filled to level,
    // e.g. how full a drive is; group starts a new group of tiles, after a
    // little more room and a faint rule.
    bool bar = false;
    bool group = false;
    // In chips: lead sets the chip apart from the ones after it, e.g. the
    // portfolio's day before the watchlist's moves.
    bool lead = false;
    // brief, when hasBrief, replaces the value on one-line summaries (the
    // ultra compact layout); empty leaves only the label.
    std::string brief;
    bool hasBrief = false;
    // tag is a word drawn small after the value, e.g. "pre".
    std::string tag;
    // spark, when it has two points or more, is drawn in a chip.
    Spark spark;
    bool HasSpark() const { return spark.points.size() + spark.ext.size() >= 2 && !spark.points.empty(); }
};

struct Column {
    std::string title;
    Align align = Align::Left;
    bool fill = false;  // takes the table's spare width
};

struct Cell {
    std::string text, url;
    Tone tone = Tone::None;
    std::string detail;  // a smaller, muted line under the text
    // An app on this PC to open url with (a Reddit reader), where it's
    // installed; the browser otherwise.
    std::string open;
    // A button for an app on this PC (watchgrab), run with localArg; drawn
    // only where the app is installed.
    std::string localApp, localArg;
    // A button that sends the monitor an action of actionType with
    // actionId; actionLabel says what it does, and actionIcon its picture
    // ("delete", a bin; a cross otherwise).
    std::string actionType, actionId, actionLabel, actionIcon;
    // A drop-down in place of the text (which model a monitor uses):
    // picking an option sends the monitor an action of choice.action with
    // choice.id and the option's value as text.
    struct Option {
        std::string label, value;
    };
    struct Choice {
        std::string action, id, value, hint;
        std::vector<Option> options;
    } choice;
    bool HasChoice() const { return !choice.action.empty() && !choice.options.empty(); }
    // A text box in place of the text (an alert's price): Enter sends the
    // monitor an action of input.action with input.id and what was typed.
    struct Input {
        std::string action, id, value, hint;
    } input;
    bool HasInput() const { return !input.action.empty(); }
};

// Slider is a checklist item's 0-100 control (a light's brightness): let
// go at a new value, it sends action with the value as text.
struct Slider {
    bool present = false;
    int value = 0;
    std::string action, hint;
};

// Swatch is a preset colour: value is sent when it's picked (e.g. "2700K"),
// show ("#rrggbb") is what it looks like.
struct Swatch {
    std::string label, value, show;
};

// Colour is a checklist item's colour swatch (a light's colour), opening a
// picker that sends action with "#rrggbb" or a preset's value.
struct Colour {
    bool present = false;
    std::string value;  // "#rrggbb" now, or empty (e.g. off)
    std::string action;
    bool wheel = false;  // any colour, not only presets
    std::vector<Swatch> presets;
};

struct Item {
    std::string title, subtitle, detail, url, image;
    Tone tone = Tone::None;
    // For checklists.
    std::string id;
    bool done = false;
    Slider slider;
    Colour colour;
    std::string open;  // as for a Cell
};

// IsAppName reports whether s can name an app the server asks a client to
// run (Cell::open): 1-32 lower-case letters, digits and hyphens, so it can't
// reach outside its own folder.
bool IsAppName(const std::string& s);

// SwitchGroup is what a switch's name is a numbered one of: "Hallway" for
// "Hallway 2"; empty when it doesn't end in a number.
std::string SwitchGroup(const std::string& title);

// ParseHexColour reads "#rrggbb" into rgb (0-1); false if it isn't one.
bool ParseHexColour(const std::string& s, float rgb[3]);
// HexColour writes rgb (0-1) as "#rrggbb".
std::string HexColour(const float rgb[3]);

// Media is what a "media" block is playing. Only local panels make these.
struct Media {
    bool playing = false;
    bool canPrevious = false, canToggle = false, canNext = false;
    double position = 0;  // seconds, as of asOf
    double duration = 0;  // seconds; 0 if unknown
    double asOf = 0;      // Unix seconds
    // id says which app's session this is, so its buttons control that
    // one when several are playing.
    std::string id;
};

// Block is one part of a monitor's panel. Only the fields for its type are
// set: "stats", "table", "list", "checklist", "media" (items[0] and media)
// or "text".
struct Block {
    std::string type, title, text;
    std::string addHint;  // a checklist takes new items when set
    std::string deleteHint;  // what a checklist's delete does, when it isn't deleting
    bool noDelete = false;   // a checklist without delete buttons
    // A checklist whose items have up and down buttons (sending "move"),
    // and what they do when it isn't moving the item in the list.
    bool movable = false;
    std::string upHint, downHint;
    // A checklist drawn as on/off switches: on while an item isn't done.
    bool switches = false;
    // A checklist drawn as small buttons in a row, each opening its
    // controls in a popup (a summary block).
    bool buttons = false;
    bool isPrivate = false;  // personal figures, hidden on request
    Media media;
    std::vector<Stat> stats;
    // A stats block drawn as chips (a grid of the watchlist's charts), and
    // other sets of its stats to switch between (Today, 1W, 1M): stats is
    // the first view's.
    bool chips = false;
    struct View {
        std::string label;
        std::vector<Stat> stats;
    };
    std::vector<View> views;
    std::vector<Column> columns;
    std::vector<std::vector<Cell>> rows;
    std::vector<Item> items;
};

struct Snapshot {
    std::string monitor, kind, title, error;
    std::string subtitle;  // what it's watching, when that isn't obvious
    // subtitleHover shows the subtitle only on hover, in place of when it
    // was updated (when Claude's usage was read).
    bool subtitleHover = false;
    bool timely = false;   // when it was updated matters at the moment
    // When the panel matters most (Unix seconds; from 0 for now, until
    // exclusive, 0 for never): it moves under Recent then. See Relevant.
    int64_t relevantFrom = 0, relevantUntil = 0;
    // It only feeds other panels (the mail reader), so it's shown with the
    // settings rather than on the dashboard.
    bool background = false;
    // calm: a change to its summary isn't news (Reddit's hot posts turning
    // over), so only being relevant or an event lifts it (see PanelTier).
    bool calm = false;
    // paste, if set, is the tooltip of a button that sends the clipboard's
    // text as a "paste" action (the dailies' share text).
    std::string paste;
    // uploadPath, if set, is a file on this machine the monitor wants
    // (e.g. RuneLite's saved farming data), with %VARS%: its lines starting
    // with one of uploadPrefixes (all if none) are sent as an "upload"
    // action when they change. See Uploader.
    std::string uploadPath;
    std::vector<std::string> uploadPrefixes;
    // uploadEvery, if set, is the fewest seconds between looks at the file
    // (it's always looked at once when the app starts).
    int64_t uploadEvery = 0;
    int64_t updated = 0;  // Unix seconds; 0 if never polled
    std::vector<Block> blocks;
    // The few things most worth seeing at a glance, shown in place of the
    // blocks when space is short. Older servers don't send it.
    std::vector<Stat> summary;
    std::string summaryStyle;  // "" for tiles, or "chips"
    // summaryBlock, if the monitor sends one, is drawn in place of the
    // summary: e.g. the top rows of its table, so it looks the same short.
    std::vector<Block> summaryBlock;  // none or one
    // settings, if the monitor sends any, are blocks for changing what it
    // watches (items and their alerts), shown behind a button on the panel.
    std::vector<Block> settings;
};

struct Event {
    int64_t id = 0;
    std::string monitor, key, title, body, url, image;
    int64_t time = 0;  // Unix seconds
    Priority priority = Priority::Normal;
    bool quiet = false;
    // expires, if set (Unix seconds), makes the event temporary: shown
    // apart from Recent until then, then dropped.
    int64_t expires = 0;
    // until, if set (Unix seconds), is when the event stops being relevant:
    // it's in Recent as usual until then, then dropped.
    int64_t until = 0;
    // updated, if set (Unix seconds), is when the server last changed the
    // event, e.g. a price move's latest figures or its coming back into
    // Recent. Changes never notify: only an event's first sending does.
    int64_t updated = 0;
};

Snapshot ParseSnapshot(const nlohmann::json& j);

// Relevant says whether a snapshot's panel matters most at time now.
bool Relevant(const Snapshot& s, int64_t now);

// HasPrivate says whether a snapshot has any private blocks or stats.
// SummaryOnly says a monitor sends only a summary, no panel (Claude's
// limits): it stays a row and never opens.
inline bool SummaryOnly(const Snapshot& s) { return s.blocks.empty() && !s.summary.empty() && s.error.empty(); }

bool HasPrivate(const Snapshot& s);
// WithoutPrivate is a snapshot with its private blocks and stats left out,
// for when the user has hidden them.
Snapshot WithoutPrivate(Snapshot s);
Event ParseEvent(const nlohmann::json& j);
Priority ParsePriority(const std::string& s);

// ParseTime parses an RFC 3339 time such as "2026-10-10T19:02:00.69+01:00"
// into Unix seconds. It returns 0 if the time can't be parsed.
int64_t ParseTime(const std::string& s);

// Ago describes how long before now a time was: "just now", "4m ago",
// "2h ago", "3d ago".
std::string Ago(int64_t then, int64_t now);

// KeepLines returns text's lines that start with one of prefixes (every
// line if there are none), joined with \n, without their \r.
std::string KeepLines(std::string_view text, const std::vector<std::string>& prefixes);

// UploadAllowed reports whether a monitor may have the file at fullPath (an
// absolute Windows path, already expanded and made full) uploaded. The
// server says which file it wants, so this keeps a compromised or misset
// server from asking for anything else: only RuneLite .properties files
// under root (the user's .runelite folder), and only chosen lines of them
// (prefixes must be given). Case doesn't matter, as on Windows.
bool UploadAllowed(std::string_view fullPath, std::string_view root, const std::vector<std::string>& prefixes);

// Arrange orders panel IDs by a saved order. Panels in saved come in that
// order; ones it doesn't mention (e.g. added since) keep their place after
// the panel they follow by default. IDs in saved that no longer exist are
// ignored.
std::vector<std::string> Arrange(const std::vector<std::string>& defaults, const std::vector<std::string>& saved);

// Move returns order with id moved to just before target, or just after it
// when after is set. Unknown IDs leave it unchanged.
std::vector<std::string> Move(std::vector<std::string> order, const std::string& id, const std::string& target,
                              bool after);

// OLED care: small, regular changes so nothing sits on the same pixels for
// hours on an OLED screen. Times are Unix seconds.
//
// OledShift is how far to move the whole window's contents at time t: one
// of eight points on a circle of radius r, moving on every three minutes.
std::pair<float, float> OledShift(int64_t t, float r);
// OledSwapSides says whether the side column swaps sides at time t, which
// it does every other hour.
bool OledSwapSides(int64_t t);
// OledDim says whether to dim at time now: ten minutes after the last
// activity (the mouse over the window), unless something new has woken it
// until wakeUntil.
bool OledDim(int64_t now, int64_t lastActivity, int64_t wakeUntil);

// UseCompact decides whether a window of this size, in pixels at this DPI
// scale, shows each monitor's summary rather than its full panel. It takes
// the current choice so that resizing near the boundary doesn't flicker.
bool UseCompact(bool compact, float width, float height, float scale);

// Show is how much of a monitor the compact layout shows: its summary row
// or its full panel. An open panel is always its full size, never cut
// short to fit (the user's call): the column scrolls instead.
enum class Show { Row, Full };

// Pin is a choice made by hand in the compact layout.
enum class Pin { Auto, Open, Closed };

// Panel is one monitor's measured heights in the compact layout.
struct Panel {
    float row = 0;   // collapsed to its summary
    float full = 0;  // with its full panel; 0 if not measured yet
    Pin pin = Pin::Auto;
    // Nothing new for a long while (see PanelTier): it never opens by
    // itself, only by hand.
    bool stale = false;
};

struct Fit {
    std::vector<Show> show;
};

// FitPanels fills a column of height with panels, gap apart. Pinned ones
// are open or closed as chosen; the rest open in order while they fit
// whole, and stay rows when they don't. Stale panels are passed over:
// they open only when pinned.
Fit FitPanels(const std::vector<Panel>& panels, float height, float gap);

// News is when a monitor last had something new, for ordering panels by
// relevance through the day: its last event (not a quiet one) and the last
// time its summary changed, with the summary's fingerprint to spot that.
struct News {
    uint64_t fingerprint = 0;
    int64_t changed = 0;  // Unix seconds
    int64_t event = 0;    // Unix seconds
};

// SummaryFingerprint sums up what a panel's summary row shows, so a change
// can be spotted. A short table's rows count as a set, so hot posts trading
// places isn't news but a new one is. 0 means nothing to go on.
uint64_t SummaryFingerprint(const Snapshot& s);

// Tier is how relevant a panel is now. Top: the server says it matters now
// (a game on, an appointment soon) or it had an event in the last
// kTopFor. Stale: neither an event nor a change to its summary for
// kStaleAfter; for a calm panel, whose summary changing isn't news, no
// event for that long. The rest are Middle.
enum class Tier { Top, Middle, Stale };
constexpr int64_t kTopFor = 2 * 3600;
constexpr int64_t kStaleAfter = 12 * 3600;
Tier PanelTier(const Snapshot& s, const News& n, int64_t now);

// ByTier orders panels (given by their tiers) top first, stale last,
// keeping their order within each tier. It returns indices.
std::vector<size_t> ByTier(const std::vector<Tier>& tiers);

// Model is the dashboard's state, built from the stream.
class Model {
public:
    // BeginSync is called when the stream connects. Monitors the server
    // doesn't send a snapshot for before EndSync are dropped, so ones
    // removed from the config disappear.
    void BeginSync();
    void EndSync();

    void ApplySnapshot(Snapshot s);
    // AddEvent stores an event and reports whether it was new. One it has
    // already is replaced, as the server updates events. Cleared ones aren't
    // stored again, e.g. when history is replayed.
    bool AddEvent(Event e);
    // Temporary events go in their own list, newest first, rather than
    // Recent. DropExpired removes the ones whose time is up, and events in
    // Recent past their until, including old ones replayed from the history.
    const std::deque<Event>& Temporary() const { return temporary_; }
    void DropExpired(int64_t now);

    // Clear removes an event from Recent; ClearAll removes every one so
    // far. They stay cleared through reconnects and, via Cleared and
    // SetCleared, restarts.
    void Clear(int64_t id);
    void ClearAll();
    // Cleared is what's been cleared: every event up to through, and ids.
    struct Cleared {
        int64_t through = 0;
        std::set<int64_t> ids;
    };
    const Cleared& GetCleared() const { return cleared_; }
    void SetCleared(Cleared c);

    const std::vector<Snapshot>& Snapshots() const { return snapshots_; }
    // Events are newest first.
    const std::deque<Event>& Events() const { return events_; }
    int64_t LastEventID() const { return lastEventID_; }
    // TitleOf returns a monitor's title, or its ID if it has no snapshot.
    std::string TitleOf(const std::string& monitor) const;

    static constexpr size_t kMaxEvents = 300;
    static constexpr size_t kMaxTemporary = 10;
    // At most this many single cleared events are remembered, the newest.
    static constexpr size_t kMaxCleared = 500;

private:
    std::vector<Snapshot> snapshots_;
    std::deque<Event> events_;
    std::deque<Event> temporary_;
    int64_t lastEventID_ = 0;
    bool syncing_ = false;
    std::set<std::string> synced_;
    Cleared cleared_;
};

}  // namespace ks
