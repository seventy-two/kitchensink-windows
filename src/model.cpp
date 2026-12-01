#include "model.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace ks {

namespace {

using nlohmann::json;

// str reads a string field, tolerating it being missing or another type.
std::string str(const json& j, const char* key) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

Tone toneNamed(const std::string& t) {
    if (t == "good") return Tone::Good;
    if (t == "bad") return Tone::Bad;
    if (t == "warn") return Tone::Warn;
    if (t == "muted") return Tone::Muted;
    if (t == "accent") return Tone::Accent;
    if (t == "rain") return Tone::Rain;
    return Tone::None;
}

Tone tone(const json& j) { return toneNamed(str(j, "tone")); }

const json& array(const json& j, const char* key) {
    static const json empty = json::array();
    auto it = j.find(key);
    if (it == j.end() || !it->is_array()) return empty;
    return *it;
}

bool flag(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() && it->get<bool>();
}

Stat parseStat(const json& j) {
    Stat st{str(j, "label"), str(j, "value"), str(j, "detail"), tone(j), {}};
    for (const auto& v : array(j, "series"))
        if (v.is_number()) st.series.push_back(v.get<float>());
    st.isPrivate = flag(j, "private");
    st.lead = flag(j, "lead");
    st.bar = flag(j, "bar");
    if (auto it = j.find("brief"); it != j.end() && it->is_string()) {
        st.brief = it->get<std::string>();
        st.hasBrief = true;
    }
    st.icon = str(j, "icon");
    st.url = str(j, "url");
    st.open = str(j, "open");
    st.tag = str(j, "tag");
    if (auto it = j.find("spark"); it != j.end() && it->is_object()) {
        const json& sp = *it;
        for (const auto& v : array(sp, "points"))
            if (v.is_number()) st.spark.points.push_back(v.get<float>());
        for (const auto& v : array(sp, "ext"))
            if (v.is_number()) st.spark.ext.push_back(v.get<float>());
        if (auto b = sp.find("base"); b != sp.end() && b->is_number()) {
            st.spark.base = b->get<float>();
            st.spark.hasBase = true;
        }
        st.spark.tone = toneNamed(str(sp, "tone"));
        st.spark.extTone = toneNamed(str(sp, "extTone"));
        st.spark.faded = flag(sp, "faded");
    }
    if (auto it = j.find("level"); it != j.end() && it->is_number()) {
        st.level = std::clamp(it->get<float>(), 0.0f, 1.0f);
        st.hasLevel = true;
    }
    return st;
}

Block parseBlock(const json& j) {
    Block b;
    b.type = str(j, "type");
    b.title = str(j, "title");
    b.text = str(j, "text");
    for (const auto& s : array(j, "stats")) b.stats.push_back(parseStat(s));
    b.chips = flag(j, "chips");
    for (const auto& v : array(j, "views")) {
        Block::View view{str(v, "label"), {}};
        for (const auto& s : array(v, "stats")) view.stats.push_back(parseStat(s));
        b.views.push_back(std::move(view));
    }
    for (const auto& c : array(j, "columns")) {
        std::string a = str(c, "align");
        auto fill = c.find("fill");
        b.columns.push_back({str(c, "title"), a == "right" ? Align::Right : a == "center" ? Align::Center : Align::Left,
                             fill != c.end() && fill->is_boolean() && fill->get<bool>()});
    }
    for (const auto& r : array(j, "rows")) {
        std::vector<Cell> row;
        for (const auto& c : r) {
            Cell cell{str(c, "text"), str(c, "url"), tone(c), str(c, "detail")};
            cell.open = str(c, "open");
            auto local = c.find("local");
            if (local != c.end() && local->is_object()) {
                cell.localApp = str(*local, "app");
                cell.localArg = str(*local, "arg");
            }
            auto action = c.find("action");
            if (action != c.end() && action->is_object()) {
                cell.actionType = str(*action, "type");
                cell.actionId = str(*action, "id");
                cell.actionLabel = str(*action, "label");
                cell.actionIcon = str(*action, "icon");
            }
            auto choice = c.find("choice");
            if (choice != c.end() && choice->is_object()) {
                cell.choice.action = str(*choice, "action");
                cell.choice.id = str(*choice, "id");
                cell.choice.value = str(*choice, "value");
                cell.choice.hint = str(*choice, "hint");
                for (const auto& o : array(*choice, "options"))
                    cell.choice.options.push_back({str(o, "label"), str(o, "value")});
            }
            auto input = c.find("input");
            if (input != c.end() && input->is_object()) {
                cell.input.action = str(*input, "action");
                cell.input.id = str(*input, "id");
                cell.input.value = str(*input, "value");
                cell.input.hint = str(*input, "hint");
            }
            row.push_back(std::move(cell));
        }
        b.rows.push_back(std::move(row));
    }
    for (const auto& i : array(j, "items")) {
        auto done = i.find("done");
        Item item{str(i, "title"), str(i, "subtitle"), str(i, "detail"), str(i, "url"), str(i, "image"),
                  tone(i), str(i, "id"), done != i.end() && done->is_boolean() && done->get<bool>()};
        item.open = str(i, "open");
        if (auto sl = i.find("slider"); sl != i.end() && sl->is_object()) {
            item.slider.present = true;
            auto v = sl->find("value");
            if (v != sl->end() && v->is_number()) item.slider.value = std::clamp(v->get<int>(), 0, 100);
            item.slider.action = str(*sl, "action");
            item.slider.hint = str(*sl, "hint");
        }
        if (auto c = i.find("colour"); c != i.end() && c->is_object()) {
            item.colour.present = true;
            item.colour.value = str(*c, "value");
            item.colour.action = str(*c, "action");
            item.colour.wheel = flag(*c, "wheel");
            for (const auto& p : array(*c, "presets"))
                item.colour.presets.push_back({str(p, "label"), str(p, "value"), str(p, "show")});
        }
        b.items.push_back(std::move(item));
    }
    b.addHint = str(j, "addHint");
    b.deleteHint = str(j, "deleteHint");
    b.noDelete = j.value("noDelete", false);
    b.movable = j.value("movable", false);
    b.upHint = str(j, "upHint");
    b.downHint = str(j, "downHint");
    b.switches = flag(j, "switch");
    b.buttons = flag(j, "buttons");
    b.isPrivate = flag(j, "private");
    return b;
}

// daysFromCivil counts days from 1970-01-01 to a date in the proleptic
// Gregorian calendar (Howard Hinnant's algorithm).
int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

}  // namespace

Priority ParsePriority(const std::string& s) {
    if (s == "low") return Priority::Low;
    if (s == "high") return Priority::High;
    return Priority::Normal;
}

bool Relevant(const Snapshot& s, int64_t now) {
    return s.relevantUntil > now && s.relevantFrom <= now;
}

Snapshot ParseSnapshot(const json& j) {
    Snapshot s;
    s.monitor = str(j, "monitor");
    s.kind = str(j, "kind");
    s.title = str(j, "title");
    s.error = str(j, "error");
    s.subtitle = str(j, "subtitle");
    s.subtitleHover = flag(j, "subtitleHover");
    s.timely = j.value("timely", false);
    s.background = j.value("background", false);
    s.calm = flag(j, "calm");
    if (j.contains("relevant") && j["relevant"].is_object()) {
        s.relevantFrom = std::max<int64_t>(0, ParseTime(str(j["relevant"], "from")));
        s.relevantUntil = std::max<int64_t>(0, ParseTime(str(j["relevant"], "until")));
    }
    s.paste = str(j, "paste");
    if (j.contains("upload") && j["upload"].is_object()) {
        s.uploadPath = str(j["upload"], "path");
        if (j["upload"].contains("every") && j["upload"]["every"].is_number_integer())
            s.uploadEvery = j["upload"]["every"].get<int64_t>();
        for (const auto& p : array(j["upload"], "prefixes"))
            if (p.is_string()) s.uploadPrefixes.push_back(p.get<std::string>());
    }
    // Go sends its zero time, year 1, for a monitor that hasn't polled yet.
    s.updated = std::max<int64_t>(0, ParseTime(str(j, "updated")));
    for (const auto& b : array(j, "blocks")) s.blocks.push_back(parseBlock(b));
    for (const auto& st : array(j, "summary")) s.summary.push_back(parseStat(st));
    s.summaryStyle = str(j, "summaryStyle");
    if (j.contains("summaryBlock") && j["summaryBlock"].is_object()) s.summaryBlock.push_back(parseBlock(j["summaryBlock"]));
    for (const auto& b : array(j, "settings")) s.settings.push_back(parseBlock(b));
    return s;
}

Fit FitPanels(const std::vector<Panel>& panels, float height, float gap) {
    Fit fit;
    fit.show.assign(panels.size(), Show::Row);
    float total = 0;
    for (size_t i = 0; i < panels.size(); i++) {
        const Panel& p = panels[i];
        bool open = p.pin == Pin::Open && p.full > 0;
        if (open) fit.show[i] = Show::Full;
        total += (open ? p.full : p.row) + gap;
    }
    for (size_t i = 0; i < panels.size(); i++) {
        const Panel& p = panels[i];
        if (p.pin != Pin::Auto || p.stale || p.full <= 0 || total - p.row + p.full > height) continue;
        fit.show[i] = Show::Full;
        total += p.full - p.row;
    }
    return fit;
}

namespace {
// FNV-1a: the same on every build, as fingerprints are kept in the config.
void mix(uint64_t& h, const std::string& s) {
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    h = (h ^ 0x1f) * 1099511628211ull;  // a separator, so "ab","c" isn't "a","bc"
}
}  // namespace

std::string SwitchGroup(const std::string& title) {
    size_t i = title.size();
    while (i > 0 && std::isdigit((unsigned char)title[i - 1])) i--;
    if (i == title.size() || i < 2 || title[i - 1] != ' ') return "";
    return title.substr(0, i - 1);
}

uint64_t SummaryFingerprint(const Snapshot& s) {
    if (s.summary.empty() && s.summaryBlock.empty()) return 0;
    uint64_t h = 1469598103934665603ull;
    for (const Stat& st : s.summary) {
        mix(h, st.label);
        mix(h, st.value);
        mix(h, st.detail);
    }
    for (const Block& b : s.summaryBlock) {
        std::vector<std::string> rows;
        for (const auto& r : b.rows) {
            std::string line;
            for (const Cell& c : r) line += c.text + '\x1f' + c.detail + '\x1e';
            rows.push_back(line);
        }
        for (const Item& it : b.items) rows.push_back(it.title + '\x1f' + (it.done ? "1" : "0") + it.colour.value);
        for (const Stat& st : b.stats) rows.push_back(st.label + '\x1f' + st.value);
        std::sort(rows.begin(), rows.end());
        for (const auto& r : rows) mix(h, r);
    }
    return h ? h : 1;
}

Tier PanelTier(const Snapshot& s, const News& n, int64_t now) {
    if (Relevant(s, now)) return Tier::Top;
    if (n.event > 0 && now - n.event < kTopFor) return Tier::Top;
    if (s.calm) return n.event > 0 && now - n.event < kStaleAfter ? Tier::Middle : Tier::Stale;
    int64_t last = std::max(n.event, n.changed);
    if (last > 0 && now - last >= kStaleAfter) return Tier::Stale;
    return Tier::Middle;
}

std::vector<size_t> ByTier(const std::vector<Tier>& tiers) {
    std::vector<size_t> out(tiers.size());
    for (size_t i = 0; i < out.size(); i++) out[i] = i;
    std::stable_sort(out.begin(), out.end(), [&](size_t a, size_t b) { return tiers[a] < tiers[b]; });
    return out;
}

std::vector<std::string> Arrange(const std::vector<std::string>& defaults, const std::vector<std::string>& saved) {
    auto has = [](const std::vector<std::string>& v, const std::string& id) {
        return std::find(v.begin(), v.end(), id) != v.end();
    };
    std::vector<std::string> out;
    for (const auto& id : saved)
        if (has(defaults, id) && !has(out, id)) out.push_back(id);
    for (size_t i = 0; i < defaults.size(); i++) {
        if (has(out, defaults[i])) continue;
        // After the panel it follows by default, or first if none.
        auto pos = out.begin();
        if (i > 0) {
            auto prev = std::find(out.begin(), out.end(), defaults[i - 1]);
            if (prev != out.end()) pos = prev + 1;
        }
        out.insert(pos, defaults[i]);
    }
    return out;
}

std::vector<std::string> Move(std::vector<std::string> order, const std::string& id, const std::string& target,
                              bool after) {
    if (id == target) return order;
    auto from = std::find(order.begin(), order.end(), id);
    if (from == order.end() || std::find(order.begin(), order.end(), target) == order.end()) return order;
    order.erase(from);
    auto to = std::find(order.begin(), order.end(), target);
    order.insert(after ? to + 1 : to, id);
    return order;
}

std::pair<float, float> OledShift(int64_t t, float r) {
    constexpr int64_t kStep = 3 * 60;
    constexpr double kPi = 3.14159265358979323846;
    double angle = double((t / kStep) % 8) * kPi / 4;
    return {float(std::round(std::cos(angle) * r)), float(std::round(std::sin(angle) * r))};
}

bool OledSwapSides(int64_t t) { return (t / 3600) % 2 == 1; }

bool OledDim(int64_t now, int64_t lastActivity, int64_t wakeUntil) {
    constexpr int64_t kIdle = 10 * 60;
    return now - lastActivity >= kIdle && now >= wakeUntil;
}

bool UseCompact(bool compact, float width, float height, float scale) {
    // Below these, at 100% scale, the full panels don't fit at a glance.
    constexpr float kHeight = 1100, kWidth = 900, kSlack = 40;
    float slack = compact ? kSlack : -kSlack;
    return height < (kHeight + slack) * scale || width < (kWidth + slack) * scale;
}

bool HasPrivate(const Snapshot& s) {
    auto stat = [](const Stat& st) { return st.isPrivate; };
    auto block = [&](const Block& b) { return b.isPrivate || std::any_of(b.stats.begin(), b.stats.end(), stat); };
    return std::any_of(s.summary.begin(), s.summary.end(), stat) ||
           std::any_of(s.blocks.begin(), s.blocks.end(), block) ||
           std::any_of(s.summaryBlock.begin(), s.summaryBlock.end(), block);
}

Snapshot WithoutPrivate(Snapshot s) {
    auto stat = [](const Stat& st) { return st.isPrivate; };
    s.summary.erase(std::remove_if(s.summary.begin(), s.summary.end(), stat), s.summary.end());
    for (auto& b : s.blocks) b.stats.erase(std::remove_if(b.stats.begin(), b.stats.end(), stat), b.stats.end());
    // A private summary block goes; the summary is shown instead.
    if (!s.summaryBlock.empty() && s.summaryBlock[0].isPrivate) s.summaryBlock.clear();
    // A stats block left with nothing goes too.
    s.blocks.erase(std::remove_if(s.blocks.begin(), s.blocks.end(),
                                  [](const Block& b) { return b.isPrivate || (b.type == "stats" && b.stats.empty()); }),
                   s.blocks.end());
    return s;
}

Event ParseEvent(const json& j) {
    Event e;
    if (auto it = j.find("id"); it != j.end() && it->is_number_integer()) e.id = it->get<int64_t>();
    e.monitor = str(j, "monitor");
    e.key = str(j, "key");
    e.title = str(j, "title");
    e.body = str(j, "body");
    e.url = str(j, "url");
    e.image = str(j, "image");
    e.time = ParseTime(str(j, "time"));
    e.priority = ParsePriority(str(j, "priority"));
    if (auto it = j.find("quiet"); it != j.end() && it->is_boolean()) e.quiet = it->get<bool>();
    if (std::string x = str(j, "expires"); !x.empty()) e.expires = ParseTime(x);
    if (std::string x = str(j, "until"); !x.empty()) e.until = ParseTime(x);
    if (std::string x = str(j, "updated"); !x.empty()) e.updated = ParseTime(x);
    return e;
}

int64_t ParseTime(const std::string& s) {
    int y, mo, d, h, mi, sec;
    int n = 0;
    if (std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &sec, &n) != 6 || n != 19) return 0;
    if (mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    size_t i = 19;
    if (i < s.size() && s[i] == '.') {
        ++i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    }
    int64_t offset = 0;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
        int oh, om;
        if (std::sscanf(s.c_str() + i + 1, "%2d:%2d", &oh, &om) != 2) return 0;
        offset = (oh * 60 + om) * 60 * (s[i] == '-' ? -1 : 1);
    } else if (i >= s.size() || (s[i] != 'Z' && s[i] != 'z')) {
        return 0;
    }
    return daysFromCivil(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec - offset;
}

std::string KeepLines(std::string_view text, const std::vector<std::string>& prefixes) {
    std::string out;
    while (!text.empty()) {
        size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        bool keep = prefixes.empty();
        for (const auto& p : prefixes)
            if (line.substr(0, p.size()) == p) keep = true;
        if (!keep || line.empty()) continue;
        if (!out.empty()) out += '\n';
        out += line;
    }
    return out;
}

std::string Ago(int64_t then, int64_t now) {
    int64_t s = now - then;
    if (then == 0) return "never";
    if (s < 60) return "just now";
    if (s < 3600) return std::to_string(s / 60) + "m ago";
    if (s < 86400) return std::to_string(s / 3600) + "h ago";
    return std::to_string(s / 86400) + "d ago";
}

void Model::BeginSync() {
    syncing_ = true;
    synced_.clear();
}

void Model::EndSync() {
    if (!syncing_) return;
    syncing_ = false;
    snapshots_.erase(std::remove_if(snapshots_.begin(), snapshots_.end(),
                                    [&](const Snapshot& s) { return !synced_.count(s.monitor); }),
                     snapshots_.end());
}

void Model::ApplySnapshot(Snapshot s) {
    if (syncing_) {
        // The server sends snapshots in config order; keep that order.
        size_t pos = synced_.size();
        synced_.insert(s.monitor);
        auto it = std::find_if(snapshots_.begin(), snapshots_.end(),
                               [&](const Snapshot& x) { return x.monitor == s.monitor; });
        if (it != snapshots_.end()) snapshots_.erase(it);
        snapshots_.insert(snapshots_.begin() + std::min(pos, snapshots_.size()), std::move(s));
        return;
    }
    for (auto& x : snapshots_) {
        if (x.monitor == s.monitor) {
            x = std::move(s);
            return;
        }
    }
    snapshots_.push_back(std::move(s));
}

bool Model::AddEvent(Event e) {
    if (e.expires > 0) {
        for (auto& x : temporary_)
            if (x.id == e.id) {
                x = std::move(e);
                return false;
            }
        lastEventID_ = std::max(lastEventID_, e.id);
        if (e.id <= cleared_.through || cleared_.ids.count(e.id)) return false;
        auto it = temporary_.begin();
        while (it != temporary_.end() && it->id > e.id) ++it;
        temporary_.insert(it, std::move(e));
        while (temporary_.size() > kMaxTemporary) temporary_.pop_back();
        return true;
    }
    // One already here has been updated, e.g. a price move since changed:
    // the new copy replaces it, without counting as new.
    for (auto& x : events_)
        if (x.id == e.id) {
            x = std::move(e);
            return false;
        }
    lastEventID_ = std::max(lastEventID_, e.id);
    if (e.id <= cleared_.through || cleared_.ids.count(e.id)) return false;
    // Keep newest first; events nearly always arrive in order.
    auto it = events_.begin();
    while (it != events_.end() && it->id > e.id) ++it;
    events_.insert(it, std::move(e));
    while (events_.size() > kMaxEvents) events_.pop_back();
    return true;
}

void Model::DropExpired(int64_t now) {
    temporary_.erase(std::remove_if(temporary_.begin(), temporary_.end(), [&](const Event& e) { return e.expires <= now; }),
                     temporary_.end());
    events_.erase(std::remove_if(events_.begin(), events_.end(), [&](const Event& e) { return e.until > 0 && e.until <= now; }),
                  events_.end());
}

void Model::Clear(int64_t id) {
    events_.erase(std::remove_if(events_.begin(), events_.end(), [&](const Event& e) { return e.id == id; }), events_.end());
    temporary_.erase(std::remove_if(temporary_.begin(), temporary_.end(), [&](const Event& e) { return e.id == id; }),
                     temporary_.end());
    if (id <= cleared_.through) return;
    cleared_.ids.insert(id);
    while (cleared_.ids.size() > kMaxCleared) cleared_.ids.erase(cleared_.ids.begin());
}

void Model::ClearAll() {
    events_.clear();
    cleared_.through = std::max(cleared_.through, lastEventID_);
    cleared_.ids.erase(cleared_.ids.begin(), cleared_.ids.upper_bound(cleared_.through));
}

void Model::SetCleared(Cleared c) {
    cleared_ = std::move(c);
    cleared_.ids.erase(cleared_.ids.begin(), cleared_.ids.upper_bound(cleared_.through));
    while (cleared_.ids.size() > kMaxCleared) cleared_.ids.erase(cleared_.ids.begin());
    events_.erase(std::remove_if(events_.begin(), events_.end(),
                                 [&](const Event& e) { return e.id <= cleared_.through || cleared_.ids.count(e.id); }),
                  events_.end());
}

bool IsAppName(const std::string& s) {
    if (s.empty() || s.size() > 32) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    return true;
}

bool ParseHexColour(const std::string& s, float rgb[3]) {
    if (s.size() != 7 || s[0] != '#') return false;
    for (size_t i = 1; i < 7; i++)
        if (!std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
    for (int i = 0; i < 3; i++) rgb[i] = std::stoi(s.substr(1 + 2 * i, 2), nullptr, 16) / 255.0f;
    return true;
}

std::string HexColour(const float rgb[3]) {
    char buf[8];
    auto byte = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", byte(rgb[0]), byte(rgb[1]), byte(rgb[2]));
    return buf;
}

std::string Model::TitleOf(const std::string& monitor) const {
    for (const auto& s : snapshots_)
        if (s.monitor == monitor && !s.title.empty()) return s.title;
    return monitor;
}

namespace {

std::string lowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return out;
}

}  // namespace

bool UploadAllowed(std::string_view fullPath, std::string_view root, const std::vector<std::string>& prefixes) {
    if (prefixes.empty() || root.empty()) return false;
    for (const auto& p : prefixes)
        if (p.empty()) return false;
    std::string path = lowerAscii(fullPath), base = lowerAscii(root);
    while (!base.empty() && (base.back() == '\\' || base.back() == '/')) base.pop_back();
    base += '\\';
    if (path.size() <= base.size() || path.compare(0, base.size(), base) != 0) return false;
    std::string rest = path.substr(base.size());
    // No climbing out, other separators, streams (file:stream) or devices.
    if (rest.find('/') != std::string::npos || rest.find(':') != std::string::npos) return false;
    size_t start = 0;
    while (start <= rest.size()) {
        size_t end = rest.find('\\', start);
        if (end == std::string::npos) end = rest.size();
        std::string part = rest.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    static const std::string ext = ".properties";
    return rest.size() > ext.size() && rest.compare(rest.size() - ext.size(), ext.size(), ext) == 0;
}

}  // namespace ks
