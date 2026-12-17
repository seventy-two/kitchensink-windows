#include "app.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <ctime>
#include <thread>
#include <tuple>

#include "imgui.h"
#include "imgui_internal.h"
#include "cat.h"
#include "weather_icon.h"
#include "local.h"
#include "retro.h"
#include "sky.h"
#include "termicon.h"

#ifndef _WIN32
// localtime_s as Windows has it (arguments the other way round to C11's).
static inline int localtime_s(std::tm* out, const std::time_t* t) { return localtime_r(t, out) ? 0 : 1; }
#endif

namespace ks {

#ifdef _WIN32
constexpr const char* kNotifyLabel = "Show Windows notifications";
constexpr const char* kStartLabel = "Start with Windows";
constexpr const char* kSystemThemeLabel = "As Windows (light or dark)";
#else
constexpr const char* kNotifyLabel = "Show desktop notifications";
constexpr const char* kStartLabel = "Start when I log in";
constexpr const char* kSystemThemeLabel = "As the system (light or dark)";
#endif

// ChipsWheel owns the mouse wheel while chips that scroll are hovered.
const ImGuiID ChipsWheel = ImHashStr("kitchensink chips wheel");

namespace {

ImU32 u32(const ImVec4& c) { return ImGui::ColorConvertFloat4ToU32(c); }

// How much a stale panel's text fades.
constexpr float kStaleAlpha = 0.5f;

ImVec4 fade(ImVec4 c, float a) {
    c.w = a;
    return c;
}

int64_t now() { return int64_t(std::time(nullptr)); }

// mix is k of the way from colour a to b, alpha and all.
ImVec4 mix(const ImVec4& a, const ImVec4& b, float k) {
    return ImVec4(a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k, a.z + (b.z - a.z) * k, a.w + (b.w - a.w) * k);
}

// clockTime is a Unix time as local hours and minutes, or a dash for 0.
std::string clockTime(int64_t t) {
    if (t == 0) return "\xE2\x80\x93";
    std::time_t tt = std::time_t(t);
    std::tm l{};
    localtime_s(&l, &tt);
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", l.tm_hour, l.tm_min);
    return buf;
}

const Priority kPriorities[] = {Priority::Low, Priority::Normal, Priority::High};
const char* kPriorityNames[] = {"Everything", "Normal and high priority", "High priority only"};

// textAligned draws text in the current table cell or line, aligned within
// the space left on it.
void textAligned(const std::string& s, Align align, const ImVec4& colour) {
    float w = ImGui::CalcTextSize(s.c_str()).x;
    float avail = ImGui::GetContentRegionAvail().x;
    if (align == Align::Right && avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
    if (align == Align::Center && avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - w) / 2);
    ImGui::TextColored(colour, "%s", s.c_str());
}

// linkHovered is set when a link is under the mouse, so a collapsed row
// drawn around it can leave the click to the link.
bool linkHovered = false;

// linkBehaviour makes the last item open url when clicked.
void linkBehaviour(const std::string& url, const std::string& app = "") {
    if (url.empty() || !ImGui::IsItemHovered()) return;
    linkHovered = true;
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, max.y), max, u32(Colours().muted));
    if (ImGui::IsItemClicked()) OpenURL(url, app);
}

void mutedText(const std::string& s) { ImGui::TextColored(Colours().muted, "%s", s.c_str()); }

// fit shortens s with an ellipsis to fit width in the current font.
std::string fit(const std::string& s, float width) {
    if (ImGui::CalcTextSize(s.c_str()).x <= width) return s;
    std::string out = s;
    while (!out.empty()) {
        // Drop one UTF-8 character: its continuation bytes, then its lead.
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
        if (!out.empty()) out.pop_back();
        while (!out.empty() && out.back() == ' ') out.pop_back();
        if (ImGui::CalcTextSize((out + "…").c_str()).x <= width) return out + "…";
    }
    return "…";
}

// fitLines shortens each line of s to fit width, as fit does.
std::string fitLines(const std::string& s, float width) {
    std::string out;
    size_t start = 0;
    for (;;) {
        size_t end = s.find('\n', start);
        out += fit(s.substr(start, end == std::string::npos ? std::string::npos : end - start), width);
        if (end == std::string::npos) return out;
        out += '\n';
        start = end + 1;
    }
}

void wrapped(const std::string& s, const ImVec4& colour) {
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(s.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// sparkline draws a series as a filled line chart, from 0 (or below) to
// top, or to the series' highest point when top is 0.
void sparkline(const std::vector<float>& v, ImVec2 size, const ImVec4& colour, float top) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    if (v.size() < 2) return;
    auto [lo, hi] = std::minmax_element(v.begin(), v.end());
    float min = std::min(*lo, 0.0f), range = std::max((top > 0 ? std::max(top, *hi) : *hi) - min, 1e-6f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    std::vector<ImVec2> pts;
    for (size_t i = 0; i < v.size(); i++)
        pts.push_back(ImVec2(p.x + size.x * float(i) / float(v.size() - 1), p.y + size.y - size.y * (v[i] - min) / range));
    float base = p.y + size.y;
    for (size_t i = 0; i + 1 < pts.size(); i++) {
        ImVec2 quad[4] = {pts[i], pts[i + 1], ImVec2(pts[i + 1].x, base), ImVec2(pts[i].x, base)};
        dl->AddConvexPolyFilled(quad, 4, u32(fade(colour, 0.18f)));
    }
    dl->AddPolyline(pts.data(), int(pts.size()), u32(colour), 0, 1.5f * ImGui::GetStyle().FramePadding.y / 6);
}

// dashed draws a line through pts in dashes of dash, with gaps as long,
// carrying the pattern on round corners.
void dashed(ImDrawList* dl, const std::vector<ImVec2>& pts, ImU32 col, float thick, float dash) {
    float along = 0;  // how far into the current dash or gap
    bool on = true;
    for (size_t i = 0; i + 1 < pts.size(); i++) {
        ImVec2 a = pts[i], b = pts[i + 1];
        float len = std::hypot(b.x - a.x, b.y - a.y), done = 0;
        while (done < len) {
            float step = std::min(dash - along, len - done);
            ImVec2 p0(a.x + (b.x - a.x) * done / len, a.y + (b.y - a.y) * done / len);
            ImVec2 p1(a.x + (b.x - a.x) * (done + step) / len, a.y + (b.y - a.y) * (done + step) / len);
            if (on) dl->AddLine(p0, p1, col, thick);
            done += step, along += step;
            if (along >= dash) along = 0, on = !on;
        }
    }
}

// sparkChart draws a chip's price line in the box at a, size across: the
// session's points (dimmed once it's over), then any extended trading
// dotted after a tick, over a faint dotted line at the base (the previous
// close). It scales to fit them all.
void sparkChart(const Spark& s, ImVec2 a, ImVec2 size, float scale) {
    const Palette& p = Colours();
    size_t n = s.points.size() + s.ext.size();
    if (s.points.empty() || n < 2) return;
    float lo = s.points[0], hi = lo;
    for (float v : s.points) lo = std::min(lo, v), hi = std::max(hi, v);
    for (float v : s.ext) lo = std::min(lo, v), hi = std::max(hi, v);
    if (s.hasBase) lo = std::min(lo, s.base), hi = std::max(hi, s.base);
    float range = std::max(hi - lo, 1e-6f), thick = 1.5f * scale;
    auto X = [&](size_t i) { return a.x + size.x * float(i) / float(n - 1); };
    auto Y = [&](float v) { return a.y + thick / 2 + (size.y - thick) * (1 - (v - lo) / range); };
    auto colour = [&](Tone t) { return t == Tone::None ? p.muted : ToneColour(t); };
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (s.hasBase) dashed(dl, {ImVec2(a.x, Y(s.base)), ImVec2(a.x + size.x, Y(s.base))}, u32(fade(p.muted, 0.5f)), scale, scale * 1.5f);
    std::vector<ImVec2> pts;
    for (size_t i = 0; i < s.points.size(); i++) pts.push_back(ImVec2(X(i), Y(s.points[i])));
    if (pts.size() >= 2) dl->AddPolyline(pts.data(), int(pts.size()), u32(fade(colour(s.tone), s.faded ? 0.55f : 1)), 0, thick);
    if (!s.ext.empty()) {
        float x = pts.back().x;
        dl->AddLine(ImVec2(x, a.y), ImVec2(x, a.y + size.y), u32(fade(p.muted, 0.6f)), scale);
        std::vector<ImVec2> ext{pts.back()};
        for (size_t i = 0; i < s.ext.size(); i++) ext.push_back(ImVec2(X(s.points.size() + i), Y(s.ext[i])));
        dashed(dl, ext, u32(colour(s.extTone)), thick, 2 * scale);
    }
}

// TagText is a stat's tag as drawn: small capitals.
std::string TagText(const std::string& tag) {
    std::string t = tag;
    for (char& c : t) c = char(std::toupper((unsigned char)c));
    return t;
}

// DrawListCanvas draws the cat and weather icons with ImGui.
class DrawListCanvas : public Canvas {
public:
    explicit DrawListCanvas(ImDrawList* dl) : dl_(dl) {}
    void Circle(Vec2f c, float r, Rgba col) override { dl_->AddCircleFilled(v(c), r, u(col)); }
    void Ellipse(Vec2f c, float rx, float ry, float rot, Rgba col) override {
        dl_->AddEllipseFilled(v(c), ImVec2(rx, ry), u(col), rot);
    }
    void Line(Vec2f a, Vec2f b, float thickness, Rgba col) override { dl_->AddLine(v(a), v(b), u(col), thickness); }
    void Polygon(const Vec2f* points, int n, Rgba col) override {
        ImVec2 pts[16];
        n = std::min(n, 16);
        for (int i = 0; i < n; i++) pts[i] = v(points[i]);
        dl_->AddConvexPolyFilled(pts, n, u(col));
    }

private:
    static ImVec2 v(Vec2f p) { return ImVec2(p.x, p.y); }
    static ImU32 u(Rgba c) { return IM_COL32(c.r, c.g, c.b, c.a); }
    ImDrawList* dl_;
};

// rgba is an opaque colour k of the way from a to b: icons overlap their
// own shapes, so they can't be see-through.
Rgba rgba(const ImVec4& a, const ImVec4& b = {}, float k = 0) {
    auto c = [&](float x, float y) { return uint8_t(std::clamp(x + (y - x) * k, 0.0f, 1.0f) * 255 + 0.5f); };
    return {c(a.x, b.x), c(a.y, b.y), c(a.z, b.z), 255};
}

// weatherIcon draws a weather icon in the square at at, size across, in
// the theme's colours: rain in its rain blue, so wet hours stand out.
void weatherIcon(const std::string& name, ImVec2 at, float size) {
    const Palette& p = Colours();
    IconColours col{rgba(p.warn), rgba(p.text), rgba(p.text, p.muted, 0.3f), rgba(p.muted, p.frame, 0.2f), rgba(p.rain), rgba(p.text), rgba(p.warn)};
    DrawListCanvas canvas(ImGui::GetWindowDrawList());
    DrawWeatherIcon(canvas, name, Vec2f{at.x, at.y}, size, col);
}

}  // namespace

#ifdef _WIN32
void OpenURL(const std::string& url, const std::string& app) {
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) return;
    if (IsAppName(app)) {
        const wchar_t* local = _wgetenv(L"LOCALAPPDATA");
        std::wstring name = Widen(app);
        std::wstring exe = std::wstring(local ? local : L"") + L"\\Programs\\" + name + L"\\" + name + L".exe";
        if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES) {
            // Quoted: the app gets the URL as one argument. URLs have no
            // quotes of their own (they'd be %22).
            if (url.find('"') == std::string::npos) {
                std::wstring arg = L"\"" + Widen(url) + L"\"";
                ShellExecuteW(nullptr, L"open", exe.c_str(), arg.c_str(), nullptr, SW_SHOWNORMAL);
                return;
            }
        }
    }
    ShellExecuteW(nullptr, L"open", Widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
#else
void OpenURL(const std::string& url, const std::string& app) {
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) return;
    (void)app;  // the user's own apps are Windows programs
    // xdg-open, double-forked so it's never left a zombie.
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            execlp("xdg-open", "xdg-open", url.c_str(), (char*)nullptr);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, nullptr, 0);
}

#endif

App::App(NativeWindow hwnd, GpuDevice device, std::function<void()> wake,
         std::function<void(const std::string&, const std::string&)> notify)
    : hwnd_(hwnd),
      config_(LoadConfig()),
      client_(std::make_unique<Client>(wake)),
      images_(std::make_unique<ImageCache>(device, wake)),
      local_(std::make_unique<LocalStats>(wake)),
      media_(std::make_unique<MediaWatcher>(wake, images_.get())),
      grabber_(std::make_unique<Grabber>(wake)),
      battery_(std::make_unique<BatteryWatcher>(wake)),
      brightness_(std::make_unique<Brightness>(hwnd, wake)),
      volume_(std::make_unique<Volume>(wake)),
      notify_(std::move(notify)) {
    // Idle dimming counts from launch, not from 1970.
    lastActivity_ = now();
    model_.SetCleared(config_.cleared);
    client_->Start(config_.url, config_.token);
    if (config_.url.empty() || config_.token.empty()) openSettings();
    lick_.Start();
    launcher_.Set(config_.apps);
    launcher_.SetPins(config_.pins, config_.barPins);
    games_.SetWake(wake);
    games_.SetSources(config_.gameFolders, config_.gameShortcuts, config_.gameNames);
    games_.Scan();
#ifdef _WIN32
    startApps_.SetWake(wake);
    startApps_.Scan();
#endif
    windows_ = std::make_unique<OpenWindows>(hwnd, wake);
    tray_ = std::make_unique<Tray>(hwnd, wake);
    applyTaskbar();
}

App::~App() {
    taskbar_.Restore(config_.taskbarAutoHide);
    if (newsDirty_) SaveConfig(config_);
    windows_.reset();
    tray_.reset();
    media_.reset();  // before images_, which it feeds
    battery_.reset();
    brightness_.reset();
    local_.reset();
    client_.reset();
    images_.reset();
}

Theme App::theme() const {
    if (config_.theme == "retro") return Theme::Retro;
    if (config_.oled.black) return Theme::Oled;
    return dark_ ? Theme::Dark : Theme::Light;
}

// mouseOverWindow says whether the cursor is over this window itself, not
// just somewhere on screen or over a window in front of it.
// noteSummary keeps when a monitor's summary last changed, for ordering
// panels by relevance.
void App::noteSummary(const Snapshot& s) {
    if (s.updated == 0) return;
    uint64_t fp = SummaryFingerprint(s);
    if (fp == 0) return;
    News& n = config_.news[s.monitor];
    if (n.fingerprint == fp) return;
    // Seen for the first time: count it as new now, rather than stale.
    n.fingerprint = fp;
    n.changed = now();
    newsDirty_ = true;
}

// tierOf is how relevant a panel is now; This PC and Now playing are always
// middling.
Tier App::tierOf(const Snapshot& s, int64_t t) const {
    if (IsLocal(s) || s.monitor == mediaPanel_.monitor) return Tier::Middle;
    auto it = config_.news.find(s.monitor);
    return PanelTier(s, it != config_.news.end() ? it->second : News{}, t);
}

bool App::stale(const Snapshot& s) const {
    return config_.relevance && tierOf(s, now()) == Tier::Stale;
}

// switchesPanel is the monitor whose short view is a row of switch
// buttons (the lights), kept in the side column, above Now playing, rather than
// among the panels; null if there's none.
const Snapshot* App::switchesPanel() const {
    for (const Snapshot& s : model_.Snapshots()) {
        if (s.background || s.summaryBlock.empty()) continue;
        const Block& b = s.summaryBlock[0];
        if (b.type == "checklist" && b.buttons && b.switches && !b.items.empty()) return &s;
    }
    return nullptr;
}

// switchesBar draws that monitor's buttons, each with a bulb, as a small
// card of its own, there whatever else is going on.
void App::switchesBar(const Snapshot& s, float width) {
    ImGui::PushID("##switches");
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Colours().card);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * scale_, 6 * scale_));
    ImGui::BeginChild(s.monitor.c_str(), ImVec2(width, 0),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    stackSwitches_ = true;
    checklistButtons(s.monitor, s.summaryBlock[0]);
    stackSwitches_ = false;
    if (!s.error.empty()) {
        ImGui::PushFont(fonts_.caption);
        wrapped(std::string(icon::Warning) + "  " + s.error, Colours().warn);
        ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    bevel(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    ImGui::PopID();
}

// slimRow says whether a panel's closed row is one slim line: its own
// choice (right-click its chevron), else the layout's.
bool App::slimRow(const std::string& id) const {
    if (auto it = config_.rowStyle.find(id); it != config_.rowStyle.end()) return it->second == "slim";
    return ultra_;
}

// rowStyleMenu is the chevron's right-click menu: compact or ultra
// compact, for this panel. A choice that matches the layout's is
// forgotten, so the panel follows the layout again.
void App::rowStyleMenu(const std::string& id) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * scale_, 6 * scale_));
    if (ImGui::BeginPopup("##rowStyle")) {
        bool slim = slimRow(id);
        int pick = -1;
        if (ImGui::MenuItem("Compact", nullptr, !slim)) pick = 0;
        if (ImGui::MenuItem("Ultra compact", nullptr, slim)) pick = 1;
        if (pick >= 0) {
            if ((pick == 1) == ultra_) config_.rowStyle.erase(id);
            else config_.rowStyle[id] = pick == 1 ? "slim" : "normal";
            SaveConfig(config_);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
}

bool App::mouseOverWindow() const { return MouseOverWindow(hwnd_); }

void App::SetScale(float scale) {
    scale_ = scale;
    ApplyTheme(theme(), scale_, compact_);
    fonts_ = LoadFonts(scale_, Colours().retro);
    fontsDirty_ = false;
}

void App::ReloadFonts() {
    fonts_ = LoadFonts(scale_, Colours().retro);
    fontsDirty_ = false;
}

void App::SetDark(bool dark) {
    dark_ = dark;
    ApplyTheme(theme(), scale_, compact_);
}

void App::PostRender(ImDrawData* data) const {
    if (!Colours().retro) return;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    float d = std::max(1.0f, std::round(1.5f * scale_));
    AddTextShadows(data, atlas->TexID, atlas->TexUvWhitePixel, ImVec2(d, d), IM_COL32(0, 0, 0, 210));
}

void App::bevel(ImVec2 min, ImVec2 max) {
    const Palette& p = Colours();
    if (!p.retro) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float t = std::max(1.0f, std::round(2 * scale_));
    dl->AddRectFilled(min, ImVec2(max.x, min.y + t), u32(p.bevelLight));
    dl->AddRectFilled(min, ImVec2(min.x + t, max.y), u32(p.bevelLight));
    dl->AddRectFilled(ImVec2(min.x, max.y - t), max, u32(p.bevelDark));
    dl->AddRectFilled(ImVec2(max.x - t, min.y), max, u32(p.bevelDark));
}

void App::Pump() {
    double t = TickMs() / 1000.0;
    net_.Sample(t);
    if (config_.hideTaskbar && t - taskbarChecked_ > 5) {
        taskbarChecked_ = t;
        taskbar_.Check();
    }
    std::vector<Inbound> in;
    client_->Drain(in);
    for (auto& m : in) {
        switch (m.type) {
        case Inbound::Type::SyncStart: model_.BeginSync(); break;
        case Inbound::Type::Ready: model_.EndSync(); break;
        case Inbound::Type::Snapshot: {
            refreshing_.erase(m.snapshot.monitor);
            std::string prefix = m.snapshot.monitor + "/";
            for (auto it = ticked_.begin(); it != ticked_.end();)
                it = it->first.rfind(prefix, 0) == 0 ? ticked_.erase(it) : std::next(it);
            noteSummary(m.snapshot);
            model_.ApplySnapshot(std::move(m.snapshot));
            break;
        }
        case Inbound::Type::Event: {
            Event e = m.event;
            // News for ordering panels, cleared or not, history or not.
            if (!e.quiet && !e.monitor.empty() && e.time > 0) {
                News& n = config_.news[e.monitor];
                if (e.time > n.event) n.event = e.time, newsDirty_ = true;
            }
            if (!model_.AddEvent(std::move(m.event))) break;
            if (e.until > 0 && e.until <= now()) break;  // missed while offline and no longer relevant
            // History from before the app started has already been seen
            // (or missed for good); events missed while offline are new.
            if (!m.history && (!e.quiet || e.expires > 0)) wakeUntil_ = now() + 2 * 60;  // OLED care: show it
            // A change to an earlier event (a move back past its level, say)
            // isn't news, even if Recent had dropped the event meanwhile.
            if (!m.history && !e.quiet && e.updated == 0 && config_.notify && e.priority >= config_.minPriority)
                pending_.push_back(std::move(e));
            break;
        }
        }
    }
    model_.DropExpired(now());
    if (client_->State() == ConnState::Connected) uploader_.Check(model_.Snapshots(), *client_);
    batteries();
    images_->Upload();
#ifdef _WIN32
    noteLaunchUse();
#endif
    local_->Take(localPanels_);
    media_->Take(mediaPanel_);

    if (pending_.empty()) return;
    if (pendingSince_ == 0) pendingSince_ = TickMs();
    if (FlushIn() > 0) return;

    // Sign-in codes are never folded into a summary: each shows on its own,
    // after the rest, and clicking it copies the code.
    std::vector<Event> codes;
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->key.rfind("code:", 0) == 0 && !it->body.empty()) {
            codes.push_back(std::move(*it));
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }
    if (pending_.empty()) {
        // nothing else to show
    } else if (pending_.size() == 1) {
        const Event& e = pending_[0];
        lastNotifyURL_ = e.url;
        lastNotifyCopy_.clear();
        notify_(e.title, e.body.empty() ? model_.TitleOf(e.monitor) : e.body);
    } else {
        // Several at once, e.g. after being offline: one summary, newest
        // first.
        lastNotifyURL_.clear();
        lastNotifyCopy_.clear();
        std::string body;
        for (size_t i = pending_.size(); i-- > 0;) {
            if (!body.empty()) body += "\n";
            body += pending_[i].title;
        }
        notify_(std::to_string(pending_.size()) + " new events", body);
    }
    for (const Event& c : codes) {
        lastNotifyURL_.clear();
        lastNotifyCopy_ = c.body;
        notify_(c.title, c.body + "  (click to copy)");
    }
    pending_.clear();
    pendingSince_ = 0;
}

void App::batteries() {
    const Snapshot* monitor = nullptr;
    for (const auto& s : model_.Snapshots())
        if (s.kind == kBatteryKind) monitor = &s;
    bool connected = client_->State() == ConnState::Connected;
    battery_->Want(monitor && connected);
    std::string text;
    if (!battery_->Take(text) || !monitor || !connected) return;
    auto data = nlohmann::json::parse(text, nullptr, false);
    if (data.is_discarded() || !data.is_object()) return;
    client_->Act(monitor->monitor, nlohmann::json{{"type", "battery"}, {"data", data}}.dump());
}

unsigned long App::FlushIn() const {
    constexpr unsigned long long kHoldMs = 1500;
    if (pendingSince_ == 0) return INFINITE;
    unsigned long long waited = TickMs() - pendingSince_;
    return waited >= kHoldMs ? 0 : (unsigned long)(kHoldMs - waited);
}

// copySecret puts text on the clipboard, marked so Windows keeps it out of
// clipboard history and cloud clipboard (it's a sign-in code). Elsewhere
// it's an ordinary copy.
#ifdef _WIN32
static void copySecret(HWND owner, const std::string& text) {
    std::wstring w(text.begin(), text.end());  // codes are ASCII
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t))) {
        memcpy(GlobalLock(mem), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(mem);
        if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    }
    if (UINT fmt = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"))
        if (HGLOBAL flag = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))) {
            *static_cast<DWORD*>(GlobalLock(flag)) = 0;
            GlobalUnlock(flag);
            if (!SetClipboardData(fmt, flag)) GlobalFree(flag);
        }
    CloseClipboard();
}
#else
static void copySecret(NativeWindow, const std::string& text) { ImGui::SetClipboardText(text.c_str()); }
#endif

bool App::NotificationClicked() {
    if (!lastNotifyCopy_.empty()) {
        copySecret(hwnd_, lastNotifyCopy_);
        lastNotifyCopy_.clear();
        return true;
    }
    if (lastNotifyURL_.empty()) return false;
    OpenURL(lastNotifyURL_);
    return true;
}

void App::Frame() {
    // One copy of the open windows for the frame: the title bar's pins,
    // the apps menu and the side column all look at it.
    openWindows_ = windows_->List();
    notePlays();
    catInterval_ = 0;  // until he's drawn
    noActivate_.swap(noActivateNext_);
    noActivateNext_.clear();
    // The wheel goes back to the dashboard once no scrolling chips held it
    // last frame.
    if (ImGui::GetKeyOwner(ImGuiKey_MouseWheelY) == ChipsWheel && wheelHeld_ < ImGui::GetFrameCount() - 1)
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGuiKeyOwner_NoOwner);
    ImGuiIO& io = ImGui::GetIO();
    ultra_ = config_.layout == "ultra";
    if (bool c = ultra_ || UseCompact(compact_, io.DisplaySize.x, io.DisplaySize.y, scale_); c != compact_) {
        compact_ = c;
        ApplyTheme(theme(), scale_, compact_);
    }
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    // The retro theme's sky, behind everything.
    if (Colours().retro) {
        const Palette& p = Colours();
        ImGui::GetWindowDrawList()->AddRectFilledMultiColor(ImVec2(0, 0), io.DisplaySize, u32(p.bgTop), u32(p.bgTop),
                                                            u32(p.bgBottom), u32(p.bgBottom));
    }

    // OLED care moves everything round a small circle, inside a margin left
    // for it. The window itself stays full size, so nothing behind it (the
    // panels being measured) shows round the edge.
    int64_t t = now();
    float margin = config_.oled.shift ? std::round(6 * scale_) : 0;
    auto [dx, dy] = config_.oled.shift ? OledShift(t, margin) : std::pair<float, float>{0.0f, 0.0f};
    ImGui::SetCursorPos(ImVec2(margin + dx, margin + dy));
    ImGui::BeginChild("##contents", ImVec2(io.DisplaySize.x - margin * 2, io.DisplaySize.y - margin * 2),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    header();
    local_->Want();
    media_->Want();

    float gap = (compact_ ? 8 : 16) * scale_;
    float avail = ImGui::GetContentRegionAvail().x;
    float feedW = avail >= 980 * scale_ ? (compact_ ? 300 : 340) * scale_ : 0;
    float cardsW = feedW > 0 ? avail - feedW - gap : avail;

    ConnState state = client_->State();
    if (state == ConnState::NotConfigured) {
        empty("Add your server's address and token to get started.", true);
    } else if (model_.Snapshots().empty() && localPanels_.empty()) {
        empty(state == ConnState::Offline ? "Can't reach the server." : "Connecting…", state == ConnState::Offline);
    } else {
        mediaBarShown_ = feedW > 0;
        sideShown_ = feedW > 0;
        std::vector<Snapshot> main = panels();

        // OLED care swaps the side column's side every other hour.
        bool feedFirst = feedW > 0 && config_.oled.swap && OledSwapSides(t);
        auto drawFeed = [&] {
            ImGui::BeginGroup();
            if (config_.cat) cat(feedW);
            ImGui::BeginChild("##temporary", ImVec2(feedW, 0), ImGuiChildFlags_AutoResizeY,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            temporaries();
            ImGui::EndChild();
            feedHeading(feedW);
            // Now playing and the landscape sit at the bottom, always the
            // same height so Recent doesn't move.
            float skyH = skyHeight(), barH = mediaBarHeight();
            float gap = 10 * scale_, tight = 4 * scale_;
            // The lights' card sits above Now playing, at its height last frame,
            // and the open windows above that; the tray over the brightness.
            const Snapshot* sw = switchesPanel();
            float swH = sw ? switchesH_ : 0;
            std::vector<TrayIcon> trayIcons = tray_->Icons();
            float windowsH = windowsBarHeight(openWindows_.size());
            float codesH = codeRowsHeight();
            float trayH = trayBarHeight(trayIcons.size(), feedW);
            float lightH = brightnessBarHeight(), volH = volumeBarHeight(), netH = netBarHeight();
            float below = (codesH > 0 ? codesH + gap : 0) + (barH > 0 ? barH + gap : 0) + (skyH > 0 ? skyH + tight : 0) + (sw ? swH + gap : 0) +
                          (lightH > 0 ? lightH + tight : 0) + (windowsH > 0 ? windowsH + gap : 0) +
                          (trayH > 0 ? trayH + tight : 0) + (netH > 0 ? netH + tight : 0) +
                          (volH > 0 ? volH + tight : 0);
            // Scrolled with the wheel; no scrollbar, which would take width
            // and get in the way.
            ImGui::BeginChild("##feed", ImVec2(feedW, -below), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            feed();
            ImGui::EndChild();
            float spacing = ImGui::GetStyle().ItemSpacing.y;
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + gap - spacing);
            if (codesH > 0) {
                codeRows(feedW);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + gap - spacing);
            }
            windowsBar(openWindows_, feedW);
            if (windowsH > 0) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + gap - spacing);
            if (sw) {
                switchesBar(*sw, feedW);
                switchesH_ = ImGui::GetItemRectSize().y;
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + gap - spacing);
            }
            mediaBar(feedW);
            if (skyH > 0) {
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + tight - spacing);
                sky(feedW, t);
            }
            if (trayH > 0) {
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + tight - spacing);
                trayBar(trayIcons, feedW);
            }
            if (netH > 0) {
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + tight - spacing);
                netBar(feedW);
            }
            if (volH > 0) {
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + tight - spacing);
                volumeBar(feedW);
            }
            if (lightH > 0) {
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + tight - spacing);
                brightnessBar(feedW);
            }
            ImGui::EndGroup();
            feedRect_ = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        };
        if (feedFirst) {
            drawFeed();
            ImGui::SameLine(0, gap);
        }
        // Like Recent, scrolled with the wheel, without a scrollbar.
        ImGui::BeginChild("##cards", ImVec2(cardsW, 0), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
        cards(ImGui::GetContentRegionAvail().x, main);
        if (config_.cat && feedW > 0) gapBelowCards();
        else gapRect_ = ImRect();
        ImGui::EndChild();
        if (feedW > 0 && !feedFirst) {
            ImGui::SameLine(0, gap);
            drawFeed();
        }
        if (feedW > 0) catBottom();
    }

    ImGui::EndChild();
    settings();
    panelSettings();
    windowAsk();

    // OLED care dims everything when the mouse hasn't been over the window
    // for a while; it's back as soon as it is.
    // ImGui's mouse position isn't enough: while the window has focus, the
    // Win32 backend reports the cursor wherever it is on screen. So ask
    // Windows whether the cursor is over this window (and not something on
    // top of it).
    if (mouseOverWindow() || settingsOpen_ || !panelSettings_.empty() || windowAsk_ != WindowAsk::None)
        lastActivity_ = t;
    bool dimmed = config_.forceDim || (config_.oled.dim && OledDim(t, lastActivity_, wakeUntil_));
    if (dimmed) ImGui::GetForegroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 153));
    // The cat isn't drawn while the window's dimmed.
    frameInterval_ = dimmed ? 0 : catInterval_;
    // The retro theme's clock shows seconds.
    if (!dimmed && Colours().retro) frameInterval_ = frameInterval_ ? std::min(frameInterval_, 1000ul) : 1000;
    // The other themes' clock shows minutes: draw again just after the next
    // one starts (dimmed too, as it's still on screen).
    else {
        unsigned long toMinute = 60000ul - static_cast<unsigned long>(std::time(nullptr) % 60) * 1000ul + 50;
        frameInterval_ = frameInterval_ ? std::min(frameInterval_, toMinute) : toMinute;
    }
    // Lick of the Day hides or shows a moment after its button's clicked;
    // draw again to show which.
    // Mango shows without focus; raise it over other windows once it's up
    // (a first start takes a few seconds).
    if (ImGui::GetTime() - mangoClicked_ < 6) {
        bool shown = mango_.Shown();
        if (shown && !mangoRaised_) {
            mango_.Raise();
            mangoRaised_ = true;
        }
        if (!shown) mangoRaised_ = false;
        frameInterval_ = frameInterval_ ? std::min(frameInterval_, 100ul) : 100;
    }
    if (ImGui::GetTime() - std::max(lickClicked_, mangoClicked_) < 1) frameInterval_ = frameInterval_ ? std::min(frameInterval_, 100ul) : 100;
    busy_ = ImGui::IsAnyItemActive() || ImGui::GetIO().WantTextInput || settingsOpen_;
    // What's new is saved now and then, not on every change (the
    // watchlist's figures change every minute).
    if (newsDirty_ && ImGui::GetTime() - newsSaved_ > 300) {
        SaveConfig(config_);
        newsDirty_ = false;
        newsSaved_ = ImGui::GetTime();
    }
    ImGui::End();
}

std::vector<Snapshot> App::panels() const {
    std::vector<Snapshot> out;
    if (!localPanels_.empty()) out.push_back(localPanels_.front());
    if (!mediaBarShown_ && !mediaPanel_.blocks.empty()) out.push_back(mediaPanel_);
    const Snapshot* sw = sideShown_ ? switchesPanel() : nullptr;
    for (const Snapshot& s : model_.Snapshots()) {
        if (s.background) continue;  // in the settings' diagnostics instead
        if (sw && s.monitor == sw->monitor) continue;  // at the top of the side column instead
        out.push_back(config_.hidePrivate ? WithoutPrivate(s) : s);
    }
    std::vector<Snapshot> arranged;
    if (config_.order.empty()) {
        arranged = std::move(out);
    } else {
        std::vector<std::string> ids;
        for (const auto& p : out) ids.push_back(p.monitor);
        for (const auto& id : Arrange(ids, config_.order))
            arranged.push_back(*std::find_if(out.begin(), out.end(), [&](const Snapshot& p) { return p.monitor == id; }));
    }
    if (!config_.relevance) return arranged;
    // What's new rises and what's had nothing new for a long while sinks,
    // each keeping the dragged order among its own.
    int64_t t = now();
    std::vector<Tier> tiers;
    for (const auto& s : arranged) tiers.push_back(tierOf(s, t));
    std::vector<Snapshot> sorted;
    for (size_t i : ByTier(tiers)) sorted.push_back(std::move(arranged[i]));
    return sorted;
}

// hoveringCard reports whether the mouse is over the card being drawn,
// including the panels inside it, even while one of its items is held.
bool App::hoveringCard() const {
    ImVec2 min = ImGui::GetWindowPos();
    ImVec2 max(min.x + ImGui::GetWindowWidth(), min.y + ImGui::GetWindowHeight());
    return ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
           ImGui::IsMouseHoveringRect(min, max);
}

bool App::InCaption(float x, float y) const {
    if (y >= captionTop_ + captionH_) return false;
    for (const ImRect& r : noDrag_)
        if (r.Contains(ImVec2(x, y))) return false;
    return true;
}

// header draws the title bar: the name and connection status on the left,
// settings and the window buttons on the right. Everything else on it
// drags the window (see InCaption).
void App::header() {
    const Palette& p = Colours();
    ImVec2 origin = ImGui::GetWindowPos();
    float width = ImGui::GetWindowWidth();
    captionH_ = (compact_ ? 36 : 44) * scale_;
    captionTop_ = origin.y;
    noDrag_.clear();

    // Windows 10 draws no border along the top of a window without a
    // standard title bar, so draw one to match the sides.
    // It belongs at the window's real edge, wherever OLED care has moved
    // the contents.
    if (!WindowMaximised(hwnd_))
        ImGui::GetBackgroundDrawList()->AddLine(ImVec2(0, 0.5f), ImVec2(ImGui::GetIO().DisplaySize.x, 0.5f), u32(p.border));

    // The retro theme's title band, with an amber rule beneath, behind the
    // window buttons too.
    if (p.retro) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 a = origin, b(origin.x + width, origin.y + captionH_);
        dl->AddRectFilledMultiColor(a, b, IM_COL32(0x24, 0x3C, 0xB4, 0xFF), IM_COL32(0x24, 0x3C, 0xB4, 0xFF),
                                    IM_COL32(0x10, 0x1E, 0x7A, 0xFF), IM_COL32(0x10, 0x1E, 0x7A, 0xFF));
        float t = std::max(2.0f, std::round(3 * scale_));
        dl->AddRectFilledMultiColor(ImVec2(a.x, b.y - t), b, IM_COL32(0xE0, 0x62, 0x00, 0xFF), IM_COL32(0xFF, 0xC8, 0x1A, 0xFF),
                                    IM_COL32(0xFF, 0xC8, 0x1A, 0xFF), IM_COL32(0xE0, 0x62, 0x00, 0xFF));
    }

    float left = windowButtons();

    ImGui::PushFont(fonts_.title);
    float titleH = ImGui::GetTextLineHeight();
    float mid = captionH_ / 2;
    ImGui::SetCursorPos(ImVec2(ImGui::GetStyle().WindowPadding.x, mid - titleH / 2));
    ImGui::TextColored(p.retro ? p.heading : p.accent, "kitchensink");
    ImGui::PopFont();

    // The clock. The retro theme's is the WeatherStar's, time then date,
    // with seconds; the others' is the date, then 24-hour time, both muted.
    std::pair<std::string, std::string> clock;
    float clockW = 0, gapW = 10 * scale_;
    {
        std::time_t tt = std::time(nullptr);
        std::tm local{};
        localtime_s(&local, &tt);
        clock = p.retro ? RetroClock(local) : PlainClock(local);
        ImGui::PushFont(p.retro ? fonts_.heading : fonts_.body);
        clockW = ImGui::CalcTextSize(clock.first.c_str()).x;
        ImGui::PopFont();
        ImGui::PushFont(fonts_.caption);
        clockW += gapW + ImGui::CalcTextSize(clock.second.c_str()).x;
        ImGui::PopFont();
    }

    ConnState state = client_->State();
    ImVec4 dot = p.muted;
    std::string status;
    switch (state) {
    case ConnState::NotConfigured: status = "Not set up"; break;
    case ConnState::Connecting: status = "Connecting…", dot = p.warn; break;
    case ConnState::Connected: status = "Live", dot = p.good; break;
    case ConnState::Offline: {
        std::string err = client_->LastError();
        status = err.empty() ? "Offline" : "Offline: " + err;
        dot = p.bad;
        break;
    }
    }
    // The dot and status sit centred on the title's line.
    ImGui::SameLine(0, 16 * scale_);
    ImGui::PushFont(fonts_.caption);
    float textH = ImGui::GetTextLineHeight();
    ImGui::SetCursorPosY(mid - textH / 2);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float r = 4 * scale_;
    // Centred on the capitals ("L" of Live), not the line box, whose
    // descender room would leave the dot sitting high.
    float dotY = pos.y + textH / 2;
    ImFont* capFont = ImGui::GetFont();
    if (const ImFontGlyph* g = capFont->FindGlyph('L'))
        dotY = pos.y + (g->Y0 + g->Y1) / 2 * (ImGui::GetFontSize() / capFont->FontSize);
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(pos.x + r, dotY), r, u32(dot));
    ImGui::Dummy(ImVec2(r * 2, textH));
    ImGui::SameLine(0, 6 * scale_);
    ImGui::SetCursorPosY(mid - textH / 2);
    // Long errors stop short of the buttons.
    ImGui::PushClipRect(ImGui::GetCursorScreenPos(), ImVec2(left - 48 * scale_ - (clockW > 0 ? clockW + 72 * scale_ : 0), origin.y + captionH_), true);
    mutedText(status);
    ImGui::PopClipRect();
    ImGui::PopFont();

    float bw = ImGui::CalcTextSize(icon::Settings).x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SameLine();
    ImGui::SetCursorPos(ImVec2(left - origin.x - 8 * scale_ - bw, mid - ImGui::GetFrameHeight() / 2));
    // Flat until hovered, like the window buttons beside it, and muted
    // like the guitar: the text colour only while hovered.
    ImVec2 at = ImGui::GetCursorScreenPos();
    bool lit = ImGui::IsMouseHoveringRect(at, ImVec2(at.x + bw, at.y + ImGui::GetFrameHeight()));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, lit ? p.text : p.muted);
    bool open = ImGui::Button(icon::Settings);
    ImGui::PopStyleColor(2);
    if (open) openSettings();
    noDrag_.push_back(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
    float buttonsLeft = ImGui::GetItemRectMin().x;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Settings");

    // Hide or show private figures, e.g. a portfolio, at a click: only
    // there when a monitor sends some, or there are private apps to hide
    // (from its right-click menu).
    const auto& snaps = model_.Snapshots();
    bool privateFigures = std::any_of(snaps.begin(), snaps.end(), [](const Snapshot& s) { return HasPrivate(s); });
    if (privateFigures || !config_.privateApps.empty()) {
        float ew = ImGui::CalcTextSize(icon::View).x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SameLine();
        ImGui::SetCursorPos(ImVec2(left - origin.x - 8 * scale_ - bw - 4 * scale_ - ew, mid - ImGui::GetFrameHeight() / 2));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, config_.hidePrivate ? p.muted : p.text);
        bool toggle = ImGui::Button(icon::View);
        ImGui::PopStyleColor(2);
        // Struck through while hidden: Windows 10's icon font has no such
        // eye.
        if (config_.hidePrivate) {
            ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(), c((a.x + b.x) / 2, (a.y + b.y) / 2);
            float r = 7 * scale_;
            ImGui::GetWindowDrawList()->AddLine(ImVec2(c.x - r, c.y - r + 2 * scale_), ImVec2(c.x + r, c.y + r + 2 * scale_),
                                                u32(p.muted), 1.5f * scale_);
        }
        noDrag_.push_back(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
        buttonsLeft = ImGui::GetItemRectMin().x;
        if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("##eyeMenu"))
            ImGui::SetTooltip("%s%s", config_.hidePrivate ? "Show private figures" : "Hide private figures",
                              config_.privateApps.empty() ? "" : "\nRight-click for private apps");
        if (toggle) {
            config_.hidePrivate = !config_.hidePrivate;
            SaveConfig(config_);
        }
        ImGui::OpenPopupOnItemClick("##eyeMenu", ImGuiPopupFlags_MouseButtonRight);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * scale_, 6 * scale_));
        if (ImGui::BeginPopup("##eyeMenu")) {
            if (privateFigures && ImGui::MenuItem("Hide private figures", nullptr, config_.hidePrivate)) {
                config_.hidePrivate = !config_.hidePrivate;
                SaveConfig(config_);
            }
            if (!config_.privateApps.empty() && ImGui::MenuItem("Hide private apps", nullptr, config_.hideApps)) {
                config_.hideApps = !config_.hideApps;
                SaveConfig(config_);
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
    }
    buttonsLeft = dimButton(buttonsLeft - 4 * scale_, mid);
    if (CanTurnDisplaysOff()) buttonsLeft = displayOffButton(buttonsLeft, mid);
    if (lick_.Installed()) buttonsLeft = lickButton(buttonsLeft - 4 * scale_, mid);
    if (mango_.Installed()) buttonsLeft = mangoButton(buttonsLeft, mid);
    if (!launcher_.BarPins().empty()) buttonsLeft = pinButtons(buttonsLeft - 4 * scale_, mid);
    // The joystick right of the apps flag (the user's ask, 23 Nov 2026).
    if (games_.Count()) buttonsLeft = gamesButton(buttonsLeft - 4 * scale_, mid);
    if (!shownApps().empty() || !launcher_.Pins().empty()) buttonsLeft = appsButton(buttonsLeft - 4 * scale_, mid);
    if (clockW > 0) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float x = buttonsLeft - 16 * scale_ - clockW;
        // The retro time is bold; the others' is regular, as dull as the date.
        ImFont* timeFont = p.retro ? fonts_.heading : fonts_.body;
        ImGui::PushFont(timeFont);
        ImVec2 ts = ImGui::CalcTextSize(clock.first.c_str());
        ImGui::PopFont();
        ImGui::PushFont(fonts_.caption);
        ImVec2 ds = ImGui::CalcTextSize(clock.second.c_str());
        ImGui::PopFont();
        // Retro: time, then date. Otherwise: date, then time, both muted.
        float timeX = p.retro ? x : x + ds.x + gapW, dateX = p.retro ? x + ts.x + gapW : x;
        ImGui::PushFont(timeFont);
        dl->AddText(ImVec2(timeX, std::round(origin.y + mid - ts.y / 2)), u32(p.retro ? p.text : p.muted), clock.first.c_str());
        ImGui::PopFont();
        ImGui::PushFont(fonts_.caption);
        dl->AddText(ImVec2(dateX, std::round(origin.y + mid - ds.y / 2)), u32(p.retro ? p.heading : p.muted), clock.second.c_str());
        ImGui::PopFont();
    }
    ImGui::SetCursorPosY(captionH_ + (compact_ ? 2 : 8) * scale_);
}

// windowButtons draws minimise, maximise and close in the top-right corner,
// like Windows' own, and returns where they start. They read the mouse
// directly rather than being ImGui items, so they keep working while the
// settings dialog is open.
float App::windowButtons() {
    const Palette& p = Colours();
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 origin = ImGui::GetWindowPos();
    float w = std::round(46 * scale_), h = captionH_;
    float x = origin.x + ImGui::GetWindowWidth();
    bool active = WindowActive(hwnd_);
    bool zoomed = WindowMaximised(hwnd_);

    ImGui::PushClipRect(origin, ImVec2(x, origin.y + h), false);
    ImGui::PushFont(fonts_.chrome);
    enum { Minimise, Maximise, Close };
    const char* glyphs[] = {icon::Minimise, zoomed ? icon::Restore : icon::Maximise, icon::Close};
#ifdef _WIN32
    const char* closeTip = "Close (asks first: keeps running in the tray)";
#else
    const char* closeTip = "Close";
#endif
    const char* tips[] = {"Minimise", zoomed ? "Restore down" : "Maximise", closeTip};
    x -= 3 * w;
    float left = x;
    bool anyHovered = false;
    for (int i = 0; i < 3; i++, x += w) {
        ImRect r(ImVec2(x, origin.y), ImVec2(x + w, origin.y + h));
        noDrag_.push_back(r);
        bool hovered = r.Contains(io.MousePos);
        bool held = hovered && io.MouseDown[0] && r.Contains(io.MouseClickedPos[0]);
        bool clicked = hovered && io.MouseReleased[0] && r.Contains(io.MouseClickedPos[0]);

        ImVec4 glyph = active ? p.text : p.muted;
        if (i == Close && (hovered || held)) {
            dl->AddRectFilled(r.Min, r.Max, held ? IM_COL32(0xC4, 0x2B, 0x1C, 0xE6) : IM_COL32(0xC4, 0x2B, 0x1C, 0xFF));
            glyph = ImVec4(1, 1, 1, 1);
        } else if (hovered) {
            float a = (held ? 0.12f : 0.07f) * (dark_ ? 1.0f : 0.8f);
            dl->AddRectFilled(r.Min, r.Max, dark_ ? u32(ImVec4(1, 1, 1, a)) : u32(ImVec4(0, 0, 0, a)));
            glyph = p.text;
        }
        ImVec2 size = ImGui::CalcTextSize(glyphs[i]);
        dl->AddText(ImVec2(std::floor(x + (w - size.x) / 2), std::floor(origin.y + (h - size.y) / 2)), u32(glyph),
                    glyphs[i]);
        if (hovered) {
            if (hoverButton_ != i) hoverButton_ = i, hoverSince_ = ImGui::GetTime();
            if (!io.MouseDown[0] && ImGui::GetTime() - hoverSince_ > 0.6) {
                ImGui::PushFont(fonts_.body);
                ImGui::SetTooltip("%s", tips[i]);
                ImGui::PopFont();
            }
            anyHovered = true;
        }
        if (clicked) {
#ifdef _WIN32
            if (i == Minimise) AskWindow(WindowAsk::Minimise);
            if (i == Close) AskWindow(WindowAsk::Close);
#else
            if (i == Minimise) MinimiseWindow(hwnd_);
            if (i == Close) CloseMainWindow(hwnd_);
#endif
            if (i == Maximise) ToggleMaximise(hwnd_);
        }
    }
    if (!anyHovered) hoverButton_ = -1;
    ImGui::PopFont();
    ImGui::PopClipRect();
    return left;
}

void App::empty(const char* message, bool settingsButton) {
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + avail.y * 0.35f);
    float w = ImGui::CalcTextSize(message).x;
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - w) / 2);
    mutedText(message);
    if (client_->State() == ConnState::Offline) {
        std::string err = client_->LastError();
        if (!err.empty()) {
            ImGui::PushFont(fonts_.caption);
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - ImGui::CalcTextSize(err.c_str()).x) / 2);
            mutedText(err);
            ImGui::PopFont();
        }
    }
    if (settingsButton) {
        ImGui::Dummy(ImVec2(0, 8 * scale_));
        const char* label = "Open settings";
        float bw = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SetCursorPosX((ImGui::GetWindowWidth() - bw) / 2);
        if (ImGui::Button(label)) openSettings();
    }
}

void App::cards(float width, const std::vector<Snapshot>& snaps) {
    cardRects_.clear();
    if (compact_) {
        compactCards(width, snaps);
        dragDrop();
        return;
    }
    float gap = 16 * scale_;
    int cols = std::max(1, int((width + gap) / (440 * scale_ + gap)));
    cols = std::min<int>(cols, int(snaps.size()));
    float colW = (width - gap * (cols - 1)) / cols;

    // Masonry: each card goes in the shortest column so far, using the
    // heights cards had last frame.
    std::vector<std::vector<size_t>> columns(cols);
    std::vector<float> heights(cols, 0);
    for (size_t i = 0; i < snaps.size(); i++) {
        int c = int(std::min_element(heights.begin(), heights.end()) - heights.begin());
        columns[c].push_back(i);
        auto it = heights_.find(snaps[i].monitor);
        heights[c] += (it != heights_.end() ? it->second : 200 * scale_) + gap;
    }
    for (int c = 0; c < cols; c++) {
        if (c > 0) ImGui::SameLine(0, gap);
        ImGui::BeginGroup();
        for (size_t i : columns[c]) {
            // A panel can be folded to its summary row even when there's
            // room for it, kept in the same list as the compact layout's.
            const std::string& id = snaps[i].monitor;
            bool collapsed = config_.collapsed.count(id) > 0, toggle = false;
            bool faded = stale(snaps[i]);
            if (faded) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * kStaleAlpha);
            if (collapsed) {
                ImGui::PushID("row");
                heights_[id] = compactCard(snaps[i], colW, Show::Row, &toggle);
                ImGui::PopID();
            } else {
                toggle = card(snaps[i], colW);
            }
            if (faded) ImGui::PopStyleVar();
            ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y * 2));
            if (!toggle) continue;
            config_.expanded.erase(id);
            if (collapsed) config_.collapsed.erase(id);
            else config_.collapsed.insert(id);
            SaveConfig(config_);
        }
        ImGui::EndGroup();
    }
    dragDrop();
}

// collapseButton is an open wide-layout panel's chevron, folding it to its
// summary row. When not shown its space is kept. It reports a click.
bool App::collapseButton(bool show, const std::string& id) {
    ImGuiStyle& st = ImGui::GetStyle();
    float bw = ImGui::CalcTextSize(icon::ChevronUp).x + st.FramePadding.x * 2;
    rowStyleMenu(id);  // every frame, so it stays open once the mouse is in it
    if (!show) {
        ImGui::Dummy(ImVec2(bw, ImGui::GetFrameHeight()));
        return false;
    }
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, Colours().muted);
    bool clicked = ImGui::Button(icon::ChevronUp);
    if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("##rowStyle"))
        ImGui::SetTooltip("Collapse\nRight-click: compact or ultra compact");
    ImGui::OpenPopupOnItemClick("##rowStyle", ImGuiPopupFlags_MouseButtonRight);
    ImGui::PopStyleColor(2);
    return clicked;
}

// card draws an open panel in the wide layout. It reports whether its
// collapse chevron was clicked.
bool App::card(const Snapshot& s, float width) {
    const Palette& p = Colours();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.card);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18 * scale_, 14 * scale_));
    ImGui::BeginChild(s.monitor.c_str(), ImVec2(width, 0),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    bool show = dragging_ == s.monitor || (dragging_.empty() && hoveringCard());
    ImGui::PushFont(fonts_.caption);
    grip(s, ImGui::GetCursorScreenPos().y + ImGui::GetFrameHeight() / 2, show);
    ImGui::PopFont();

    // What's being watched on the left, if the monitor says; when it was
    // updated and refresh on the right. Local panels need neither, and
    // the age only shows on hover, for monitors where it matters now.
    bool local = IsLocal(s);
    bool collapse = false;
    ImGui::PushID(s.monitor.c_str());
    ImGui::PushID("collapse");
    if (local && s.subtitle.empty()) {
        // No top line to put it on: it floats in the corner on hover.
        ImGui::PushFont(fonts_.caption);
        ImVec2 saved = ImGui::GetCursorScreenPos();
        float bw = ImGui::CalcTextSize(icon::ChevronUp).x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SetCursorScreenPos(ImVec2(saved.x + ImGui::GetContentRegionAvail().x - bw, saved.y));
        if (show) collapse = collapseButton(true, s.monitor);
        ImGui::SetCursorScreenPos(saved);
        ImGui::PopFont();
    } else {
        ImGui::PushFont(fonts_.caption);
        ImGuiStyle& st = ImGui::GetStyle();
        float cw = ImGui::CalcTextSize(icon::ChevronUp).x + st.FramePadding.x * 2 + st.ItemSpacing.x;
        ImGui::AlignTextToFramePadding();
        mutedText(s.subtitle);
        if (local) ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - cw + st.ItemSpacing.x);
        if (!local) {
            bool pending = refreshing_.count(s.monitor) && ImGui::GetTime() - refreshing_[s.monitor] < 15;
            std::string when = pending                     ? "refreshing…"
                               : show && s.timely && s.updated ? "updated " + Ago(s.updated, now())
                                                               : "";
            ImGuiStyle& st = ImGui::GetStyle();
            float bw = ImGui::CalcTextSize(icon::Refresh).x + st.FramePadding.x * 2;
            float ww = ImGui::CalcTextSize(when.c_str()).x;
            float pw = s.paste.empty() ? 0 : ImGui::CalcTextSize(icon::Paste).x + st.FramePadding.x * 2 + st.ItemSpacing.x;
            float gw = s.settings.empty() ? 0 : ImGui::CalcTextSize(icon::Gear).x + st.FramePadding.x * 2 + st.ItemSpacing.x;
            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - bw - pw - gw - ww - cw - st.ItemSpacing.x);
            ImGui::AlignTextToFramePadding();
            mutedText(when);
            if (!s.paste.empty()) {
                ImGui::SameLine();
                if (show) pasteButton(s);
                else ImGui::Dummy(ImVec2(pw - st.ItemSpacing.x, ImGui::GetFrameHeight()));
            }
            if (!s.settings.empty()) {
                ImGui::SameLine();
                if (show) gearButton(s);
                else ImGui::Dummy(ImVec2(gw - st.ItemSpacing.x, ImGui::GetFrameHeight()));
            }
            ImGui::SameLine();
            if (show) refreshButton(s);
            else ImGui::Dummy(ImVec2(bw, ImGui::GetFrameHeight()));
            ImGui::SameLine();
        }
        collapse = collapseButton(show, s.monitor);
        ImGui::PopFont();
    }
    ImGui::PopID();
    ImGui::PopID();

    if (!s.error.empty()) {
        ImGui::PushFont(fonts_.caption);
        wrapped(std::string(icon::Warning) + "  " + s.error, p.warn);
        ImGui::PopFont();
    }
    if (SummaryOnly(s)) summary(s.summary, ImGui::GetContentRegionAvail().x);
    else if (s.blocks.empty() && s.error.empty()) mutedText("Waiting for the first check…");

    for (size_t i = 0; i < s.blocks.size(); i++) {
        ImGui::PushID(int(i));
        ImGui::Dummy(ImVec2(0, 2 * scale_));
        block(s.monitor, s.blocks[i]);
        ImGui::PopID();
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();
    bevel(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    heights_[s.monitor] = ImGui::GetItemRectSize().y;
    cardRects_.push_back({s.monitor, ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax())});
    return collapse;
}

void App::refreshButton(const Snapshot& s) {
    bool pending = refreshing_.count(s.monitor) && ImGui::GetTime() - refreshing_[s.monitor] < 15;
    // Dim, flat until hovered: it's rarely needed.
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, Colours().muted);
    ImGui::PushID(s.monitor.c_str());
    ImGui::BeginDisabled(pending);
    if (ImGui::Button(icon::Refresh)) {
        refreshing_[s.monitor] = ImGui::GetTime();
        client_->Refresh(s.monitor);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        std::string tip = pending ? "Checking…" : "Check now";
        if (!pending && s.updated) tip += " (updated " + Ago(s.updated, now()) + ")";
        ImGui::SetTooltip("%s", tip.c_str());
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    ImGui::PopStyleColor(2);
}

// actionButton is a table cell's button that sends its monitor an action,
// e.g. eBay's ignore (a cross) or hide (a bin). It shows only while its row is hovered (show), its
// space kept so nothing moves. Once sent it shows a tick until the server's
// next snapshot, which usually drops the button.
// choiceCell is a table cell's drop-down, e.g. which model a monitor
// uses: picking an option sends its monitor the choice's action with the
// option's value. The pick shows at once, until the next snapshot agrees.
void App::choiceCell(const std::string& monitor, const Cell& cell) {
    const Cell::Choice& ch = cell.choice;
    std::string key = monitor + "\n" + ch.action + "\n" + ch.id;
    std::string value = ch.value;
    if (auto it = pickedChoices_.find(key); it != pickedChoices_.end()) {
        if (it->second.first == ch.value || ImGui::GetTime() - it->second.second > 15) pickedChoices_.erase(it);
        else value = it->second.first;
    }
    std::string label = cell.text;
    for (const auto& o : ch.options)
        if (o.value == value) label = o.label;
    ImGui::PushID(key.c_str());
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::PushStyleColor(ImGuiCol_Text, ToneColour(cell.tone));
    bool open = ImGui::BeginCombo("##choice", label.c_str());
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered() && !open && !ch.hint.empty()) ImGui::SetTooltip("%s", ch.hint.c_str());
    if (open) {
        for (const auto& o : ch.options) {
            bool chosen = o.value == value;
            if (ImGui::Selectable(o.label.c_str(), chosen) && !chosen) {
                pickedChoices_[key] = {o.value, ImGui::GetTime()};
                client_->Act(monitor, nlohmann::json{{"type", ch.action}, {"id", ch.id}, {"text", o.value}}.dump());
            }
            if (chosen) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

void App::actionButton(const std::string& monitor, const Cell& cell, bool show) {
    std::string key = monitor + "\n" + cell.actionType + "\n" + cell.actionId;
    bool sent = sentActions_.count(key) > 0;
    if (!show && !sent) {
        ImGui::Dummy(ImVec2(ImGui::CalcTextSize(icon::Dismiss).x + 8 * scale_, ImGui::GetTextLineHeight()));
        return;
    }
    ImGui::PushID(key.c_str());
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, Colours().muted);
    if (sent) {
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0, 0, 0, 0));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4 * scale_, 0));
    const char* glyph = cell.actionIcon == "delete" ? icon::Delete : icon::Dismiss;
    if (ImGui::Button(sent ? icon::CheckMark : glyph) && !sent) {
        sentActions_.insert(key);
        client_->Act(monitor, nlohmann::json{{"type", cell.actionType}, {"id", cell.actionId}}.dump());
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", sent ? "Done" : cell.actionLabel.c_str());
        localHovered_ = true;
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(sent ? 4 : 2);
    ImGui::PopID();
}

// localButton is a table cell's button for an app on this PC: watchgrab's
// download, showing how the film stands with it.
void App::localButton(const Cell& cell) {
    GrabView v = ViewGrab(grabber_->Get(cell.localArg));
    const char* glyph = v.icon == GrabView::Busy      ? icon::Refresh
                        : v.icon == GrabView::Done    ? icon::CheckMark
                        : v.icon == GrabView::Warning ? icon::Warning
                                                      : icon::Download;
    ImVec4 colour = v.tone == Tone::None ? Colours().accent : ToneColour(v.tone);
    ImGui::PushID(cell.localArg.c_str());
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    if (!v.clickable) {
        // A state, not a button: full colour, no highlight.
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0, 0, 0, 0));
    }
    // No vertical padding, so the row stays a line of text tall.
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4 * scale_, 0));
    if (ImGui::Button(glyph) && v.clickable) grabber_->Start(cell.localArg);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", v.tooltip.c_str());
        localHovered_ = true;
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(v.clickable ? 2 : 4);
    ImGui::PopID();
}

void App::pasteButton(const Snapshot& s) {
    bool sent = pasted_.count(s.monitor) && ImGui::GetTime() - pasted_[s.monitor] < 3;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, Colours().muted);
    ImGui::PushID(s.monitor.c_str());
    if (ImGui::Button(icon::Paste)) {
        const char* text = ImGui::GetClipboardText();
        client_->Act(s.monitor, nlohmann::json{{"type", "paste"}, {"text", text ? text : ""}}.dump());
        pasted_[s.monitor] = ImGui::GetTime();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", sent ? "Sent" : s.paste.c_str());
    ImGui::PopID();
    ImGui::PopStyleColor(2);
}

void App::gearButton(const Snapshot& s) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, Colours().muted);
    ImGui::PushID(s.monitor.c_str());
    if (ImGui::Button(icon::Gear)) panelSettings_ = s.monitor;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s settings", s.title.c_str());
    ImGui::PopID();
    ImGui::PopStyleColor(2);
}

void App::panelSettings() {
    const Snapshot* snap = nullptr;
    for (const Snapshot& s : model_.Snapshots())
        if (s.monitor == panelSettings_) snap = &s;
    if (!snap || snap->settings.empty()) {
        panelSettings_.clear();
        return;
    }
    if (windowAsk_ == WindowAsk::None && !ImGui::IsPopupOpen("##panelSettings")) ImGui::OpenPopup("##panelSettings");
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2, io.DisplaySize.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(760 * scale_, io.DisplaySize.x - 32 * scale_), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24 * scale_, 20 * scale_));
    bool open = ImGui::BeginPopupModal("##panelSettings", nullptr,
                                       ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                           ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    if (!open) return;
    ImGui::PushFont(fonts_.title);
    ImGui::TextColored(Colours().heading, "%s", snap->title.c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    // Drawn as an open panel's blocks: full size, measured on their own.
    bool slim = slimBlock_;
    std::vector<const Block*> measure;
    std::swap(measure, measure_);
    slimBlock_ = false;
    for (size_t i = 0; i < snap->settings.size(); i++) {
        ImGui::PushID(int(i));
        block(snap->monitor, snap->settings[i]);
        ImGui::PopID();
    }
    slimBlock_ = slim;
    std::swap(measure, measure_);
    ImGui::Dummy(ImVec2(0, 8 * scale_));
    float bw = 96 * scale_;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - bw);
    if (ImGui::Button("Close", ImVec2(bw, 0)) || (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive())) {
        panelSettings_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void App::inputCell(const std::string& monitor, const Cell& cell) {
    const Cell::Input& in = cell.input;
    std::string key = monitor + "\n" + in.action + "\n" + in.id;
    ImGui::PushID(key.c_str());
    bool fresh = !inputs_.count(key);
    InputState& st = inputs_[key];
    // The server's value replaces the text unless it's being edited.
    if (fresh || (st.from != in.value && ImGui::GetActiveID() != ImGui::GetID("##input"))) {
        snprintf(st.buf, sizeof st.buf, "%s", in.value.c_str());
        st.from = in.value;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##input", in.hint.c_str(), st.buf, sizeof st.buf, ImGuiInputTextFlags_EnterReturnsTrue)) {
        nlohmann::json a{{"type", in.action}, {"text", std::string(st.buf)}};
        if (!in.id.empty()) a["id"] = in.id;
        client_->Act(monitor, a.dump());
        // A box for adding something empties once it's sent.
        if (in.value.empty() && in.id.empty()) st.buf[0] = 0;
    }
    ImGui::PopID();
}

// compactCards fills the space with one row per monitor, full width so the
// summaries line up, opening as many full panels as fit (see FitPanels).
void App::compactCards(float width, const std::vector<Snapshot>& snaps) {
    float gap = (ultra_ ? 3 : 8) * scale_;
    float height = ImGui::GetContentRegionAvail().y;

    // Measure every monitor each way at this width, in a window kept behind
    // the main one, whose opaque background hides it and which takes the
    // mouse first. Each copy is drawn at the top of the screen, on top of
    // the others: ImGui stops laying out child windows it can't see, so a
    // copy pushed off the bottom would keep a stale size.
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::Begin("##measure", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
    std::vector<Panel> panels;
    ImVec2 origin = ImGui::GetCursorScreenPos();
    for (const auto& s : snaps) {
        ImGui::PushID(s.monitor.c_str());
        Panel p;
        ImGui::SetCursorScreenPos(origin);
        ImGui::PushID("row");
        p.row = compactCard(s, width, Show::Row, nullptr);
        ImGui::PopID();
        ImGui::SetCursorScreenPos(origin);
        ImGui::PushID("full");
        p.full = compactCard(s, width, Show::Full, nullptr);
        ImGui::PopID();
        ImGui::PopID();
        p.pin = SummaryOnly(s)                      ? Pin::Closed
                : config_.expanded.count(s.monitor)  ? Pin::Open
                : config_.collapsed.count(s.monitor) ? Pin::Closed
                                                     : Pin::Auto;
        p.stale = stale(s);
        panels.push_back(p);
    }
    ImGui::End();

    Fit fit = FitPanels(panels, height, gap);
    for (size_t i = 0; i < snaps.size(); i++) {
        bool clicked = false;
        // A stale panel fades, unless it's open.
        bool faded = panels[i].stale && fit.show[i] == Show::Row;
        if (faded) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * kStaleAlpha);
        compactCard(snaps[i], width, fit.show[i], &clicked);
        if (faded) ImGui::PopStyleVar();
        ImGui::Dummy(ImVec2(0, gap - ImGui::GetStyle().ItemSpacing.y * 2));
        if (!clicked || SummaryOnly(snaps[i])) continue;
        // Open or close it, keeping that choice only while it differs from
        // what would happen by itself, so a pin doesn't outlive its use.
        const std::string& id = snaps[i].monitor;
        bool open = fit.show[i] == Show::Row;
        panels[i].pin = Pin::Auto;
        bool automatic = FitPanels(panels, height, gap).show[i] != Show::Row;
        config_.expanded.erase(id);
        config_.collapsed.erase(id);
        if (open != automatic) (open ? config_.expanded : config_.collapsed).insert(id);
        SaveConfig(config_);
    }
}

// compactCard draws one monitor: collapsed, a row of its summary; open,
// its full panel. Either way the top line ends in the same two slots,
// refresh then the chevron in the corner, so they line up down the column;
// an open panel keeps that corner to itself, at its full height. It sets *clicked when the row (or an open panel's corner
// strip) is clicked; with no clicked, it's only being measured and ignores
// the mouse. It returns the card's height.
float App::compactCard(const Snapshot& s, float width, Show show, bool* clicked) {
    const Palette& p = Colours();
    bool open = show != Show::Row;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.card);
    // Wide enough at the sides for the grip in the left margin.
    // Ultra compact: a closed panel is one slim line.
    // Open, it's the full panel whatever the layout.
    bool slim = slimRow(s.monitor) && !open;
    float padY = (slim ? 3 : 8) * scale_;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18 * scale_, padY));
    ImGui::BeginChild(s.monitor.c_str(), ImVec2(width, 0),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImVec2 top = ImGui::GetCursorScreenPos();
    ImVec2 winMin = ImGui::GetWindowPos();
    float winRight = winMin.x + ImGui::GetWindowWidth();
    float avail = ImGui::GetContentRegionAvail().x;
    const ImGuiStyle& st = ImGui::GetStyle();
    bool local = IsLocal(s);
    bool failed = !s.error.empty();

    // The two slots at the right of the top line, each a button wide.
    ImGui::PushFont(fonts_.caption);
    float lineH = ImGui::GetFrameHeight();
    float slot = ImGui::CalcTextSize(icon::Refresh).x + st.FramePadding.x * 2;
    float cw = ImGui::CalcTextSize(icon::ChevronDown).x;
    ImGui::PopFont();
    float chevronX = top.x + avail - slot;
    float refreshX = chevronX - 2 * scale_ - slot;
    bool paste = !local && !s.paste.empty();
    float pasteX = refreshX - 2 * scale_ - slot;
    bool gear = !local && !s.settings.empty();
    float gearX = (paste ? pasteX : refreshX) - 2 * scale_ - slot;
    float controlsX = local ? chevronX : gear ? gearX : paste ? pasteX : refreshX;

    // The grip and buttons only show while the mouse is over the panel (or
    // it's being dragged); their places stay kept so nothing moves.
    bool shown = clicked && (dragging_ == s.monitor || (dragging_.empty() && hoveringCard()));
    bool onButton = grip(s, top.y + lineH / 2, shown);
    auto controls = [&](bool lit) {
        ImGui::PushFont(fonts_.caption);
        if (shown && !SummaryOnly(s)) {
            ImGui::SetCursorScreenPos(ImVec2(chevronX + (slot - cw) / 2, top.y + st.FramePadding.y));
            ImGui::TextColored(lit ? p.text : p.muted, "%s", open ? icon::ChevronUp : icon::ChevronDown);
            // Right-click it to choose this panel's closed look.
            if (ImGui::IsMouseHoveringRect(ImVec2(chevronX, top.y), ImVec2(chevronX + slot, top.y + lineH))) {
                // A left click still opens or closes the panel, as anywhere on the row.
                if (!ImGui::IsPopupOpen("##rowStyle")) ImGui::SetTooltip("Right-click: compact or ultra compact");
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("##rowStyle");
            }
        }
        if (clicked) {
            ImGui::PopFont();
            rowStyleMenu(s.monitor);
            ImGui::PushFont(fonts_.caption);
        }
        if (!local) {
            ImGui::SetCursorScreenPos(ImVec2(refreshX, top.y));
            if (shown) {
                refreshButton(s);
                onButton = onButton || ImGui::IsItemHovered();
            } else {
                ImGui::Dummy(ImVec2(slot, lineH));
            }
        }
        if (paste) {
            ImGui::SetCursorScreenPos(ImVec2(pasteX, top.y));
            if (shown) {
                pasteButton(s);
                onButton = onButton || ImGui::IsItemHovered();
            } else {
                ImGui::Dummy(ImVec2(slot, lineH));
            }
        }
        if (gear) {
            ImGui::SetCursorScreenPos(ImVec2(gearX, top.y));
            if (shown) {
                gearButton(s);
                onButton = onButton || ImGui::IsItemHovered();
            } else {
                ImGui::Dummy(ImVec2(slot, lineH));
            }
        }
        ImGui::PopFont();
    };

    if (!open) {
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);
        controls(false);
        // When it was updated, left of the slots; only the server's
        // monitors have one, and it only shows on hover, where it matters
        // now. Its space is kept, so the summary doesn't move.
        float x = controlsX;
        // A short table is drawn as the open panel's body, which has no
        // such text: hover the refresh button for it.
        bool asPanel = !s.summaryBlock.empty();
        // Chips can have the room kept for it (it only shows on hover):
        // then it's left out if they reach it.
        float chipsW = avail - (top.x + avail - x + 16 * scale_);
        std::string when;
        bool hidden = true;
        if (!local && !asPanel) {
            bool pending = refreshing_.count(s.monitor) && ImGui::GetTime() - refreshing_[s.monitor] < 15;
            when = failed      ? std::string(icon::Warning) + "  Failed"
                   : pending   ? "refreshing…"
                   : s.updated ? (s.subtitleHover && !s.subtitle.empty() ? s.subtitle
                                  : s.timely                           ? Ago(s.updated, now())
                                                                       : "")
                               : "waiting…";
            hidden = !failed && !pending && s.updated && !shown;
            ImGui::PushFont(fonts_.caption);
            if (!when.empty()) x -= ImGui::CalcTextSize(when.c_str()).x + 4 * scale_;
            ImGui::PopFont();
        }
        float whenX = x;
        // drawWhen draws it, unless something on its line reaches it.
        auto drawWhen = [&](float reach) {
            if (when.empty() || hidden || reach > whenX - 8 * scale_) return;
            ImGui::PushFont(fonts_.caption);
            ImGui::SetCursorScreenPos(ImVec2(whenX, top.y + st.FramePadding.y));
            ImGui::TextColored(failed ? p.warn : p.muted, "%s", when.c_str());
            if (failed && clicked && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.error.c_str());
            ImGui::PopFont();
        };
        float rightW = top.x + avail - x + 16 * scale_;
        float bottom = top.y + lineH;

        // On the left: what's being watched, if the monitor says, then the
        // summary, which shares the controls' line when there's no
        // subtitle above it.
        float y = top.y;
        if (!s.subtitle.empty() && !asPanel && !slim && !s.subtitleHover) {
            ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + st.FramePadding.y));
            ImGui::PushFont(fonts_.caption);
            mutedText(fit(s.subtitle, avail - rightW));
            ImGui::PopFont();
            y = bottom;
        }
        ImGui::SetCursorScreenPos(ImVec2(top.x, y));
        if (asPanel) {
            // The panel's own look, cut short: placed, sized and measured
            // as the open panel is, so opening it only adds rows. In a
            // window of its own, as a table splits the draw list and this
            // row has split it already.
            ImGui::SetCursorScreenPos(top);
            ImGui::BeginChild("##short", ImVec2(avail - (top.x + avail - controlsX + 8 * scale_), 0),
                              ImGuiChildFlags_AutoResizeY,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                                  ImGuiWindowFlags_NoScrollWithMouse);
            localHovered_ = linkHovered = false;
            measure_ = fullTables(s, s.summaryBlock[0]);
            // A short table with no rows (Big box with nothing worth a
            // look today) shows nothing, not even its headings.
            const bool none = s.summaryBlock[0].type == "table" && s.summaryBlock[0].rows.empty();
            if (none) {
                if (!slim) panelHead(s);
                ImGui::Dummy(ImVec2(0, 0));
            } else if (slim) {
                // Only its first row, without the headings; buttons smaller.
                Block b = s.summaryBlock[0];
                if (b.type == "table" && b.rows.size() > 1) b.rows.resize(1);
                b.title.clear();
                slimBlock_ = true;
                block(s.monitor, b);
                slimBlock_ = false;
            } else {
                panelHead(s);
                block(s.monitor, s.summaryBlock[0]);
            }
            measure_.clear();
            // A click on a link or local button is for it, not the row.
            onButton = onButton || localHovered_ || (clicked && linkHovered);
            ImGui::EndChild();
        } else if (!s.summary.empty()) {
            if (slim) {
                float w = !failed ? chipsW : avail - rightW;
                onButton = slimStats(s.summary, w, s.summaryStyle == "chips", clicked && dragging_.empty()) || onButton;
                drawWhen(ImGui::GetItemRectMax().x);
            } else if (s.summaryStyle == "chips") {
                float w = y == top.y && !failed ? chipsW : avail - (y == top.y ? rightW : 0);
                onButton = chips(s.summary, w, clicked && dragging_.empty()) || onButton;
                drawWhen(y == top.y ? ImGui::GetItemRectMax().x : 0);
            } else {
                // A line of bars (Claude's limits) sharing the controls'
                // line sits level with the text beside them.
                bool barsOnly = std::all_of(s.summary.begin(), s.summary.end(), [](const Stat& t) { return t.bar; });
                if (barsOnly && y == top.y) ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + st.FramePadding.y));
                summary(s.summary, avail - (y == top.y ? rightW : 0));
                drawWhen(0);
            }
        } else if (s.blocks.empty() && !failed) {
            mutedText("Waiting for the first check…");
            drawWhen(0);
        } else {
            mutedText("Click for details");
            drawWhen(0);
        }
        bottom = std::max(bottom, ImGui::GetItemRectMax().y);

        // Clicking anywhere on the row, bar the buttons, links and grip, opens it.
        ImVec2 hitMin = winMin, hitMax(winRight, bottom + padY);
        dl->ChannelsSetCurrent(0);
        bool hovered = clicked && dragging_.empty() && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                       ImGui::IsMouseHoveringRect(hitMin, hitMax) && !onButton;
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            dl->AddRectFilled(hitMin, hitMax, u32(p.hover));
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) *clicked = true;
        }
        dl->ChannelsMerge();
        ImGui::SetCursorScreenPos(ImVec2(top.x, bottom));
        ImGui::Dummy(ImVec2(avail, 0));
    } else {
        // The panel takes the width bar a strip down the right holding the
        // slots; clicking the strip closes it.
        float strip = top.x + avail - controlsX + 8 * scale_;
        ImVec2 hitMin(controlsX - 4 * scale_, winMin.y), hitMax(winRight, winMin.y + ImGui::GetWindowHeight());
        bool inStrip = clicked && dragging_.empty() && ImGui::IsWindowHovered() &&
                       ImGui::IsMouseHoveringRect(hitMin, hitMax);
        controls(inStrip && !onButton);
        if (inStrip && !onButton) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) *clicked = true;
        }

        ImGui::SetCursorScreenPos(top);
        // Always its full height: the column scrolls, not the panel.
        ImGui::BeginChild("##body", ImVec2(avail - strip, 0), ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse);
        panelHead(s);
        for (size_t i = 0; i < s.blocks.size(); i++) {
            ImGui::PushID(int(i));
            if (i > 0) ImGui::Dummy(ImVec2(0, 2 * scale_));
            block(s.monitor, s.blocks[i]);
            ImGui::PopID();
        }
        ImGui::EndChild();
        float bottom = std::max(ImGui::GetItemRectMax().y, top.y + lineH);
        ImGui::SetCursorScreenPos(ImVec2(top.x, bottom));
        ImGui::Dummy(ImVec2(avail, 0));
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    bevel(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    if (clicked) cardRects_.push_back({s.monitor, ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax())});
    return ImGui::GetItemRectSize().y;
}

// panelHead draws what an open panel shows above its blocks: the subtitle
// and the last error. A short table's row draws it too, to match.
void App::panelHead(const Snapshot& s) {
    ImGui::PushFont(fonts_.caption);
    if (!s.subtitle.empty()) wrapped(s.subtitle, Colours().muted);
    if (!s.error.empty()) wrapped(std::string(icon::Warning) + "  " + s.error, Colours().warn);
    ImGui::PopFont();
}

// fullTables finds the panel's tables that a short table is cut from (the
// same columns), so the short one's columns are as wide as the full one's.
std::vector<const Block*> App::fullTables(const Snapshot& s, const Block& b) {
    std::vector<const Block*> out;
    for (const auto& full : s.blocks) {
        if (full.type != "table" || full.columns.size() != b.columns.size()) continue;
        bool same = true;
        for (size_t c = 0; c < b.columns.size() && same; c++) same = full.columns[c].title == b.columns[c].title;
        if (same) out.push_back(&full);
    }
    return out;
}

// grip draws the six dots that drag a panel, in the card's left margin,
// centred on y, and starts a drag from them; when not shown it does
// nothing. It reports whether the mouse is over them.
bool App::grip(const Snapshot& s, float y, bool shown) {
    if (!shown) return false;
    const Palette& p = Colours();
    ImVec2 winMin = ImGui::GetWindowPos();
    float dot = std::max(2.0f, std::round(2 * scale_)), step = dot * 2;
    float x = winMin.x + std::round(6 * scale_), h = step * 2 + dot;
    ImRect hit(ImVec2(winMin.x, y - h / 2 - 4 * scale_), ImVec2(x + step + dot + 3 * scale_, y + h / 2 + 4 * scale_));

    // The margin is outside the window's clip rect, so widen it.
    ImGui::PushClipRect(winMin, ImVec2(winMin.x + ImGui::GetWindowWidth(), winMin.y + ImGui::GetWindowHeight()), false);
    bool hovered = false;
    bool dragging = dragging_ == s.monitor;
    {
        ImVec2 saved = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(hit.Min);
        ImGui::PushID("##grip");
        ImGui::InvisibleButton("##grip", hit.GetSize());
        ImGui::PopID();
        hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3)) dragging_ = s.monitor;
        if (hovered && !dragging) ImGui::SetTooltip("Drag to move");
        if (hovered || dragging) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        ImGui::SetCursorScreenPos(saved);
    }
    ImVec4 colour = hovered || dragging ? p.text : fade(p.muted, 0.6f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int row = 0; row < 3; row++)
        for (int col = 0; col < 2; col++) {
            ImVec2 a(x + col * step, std::round(y - h / 2 + row * step));
            dl->AddRectFilled(a, ImVec2(a.x + dot, a.y + dot), u32(colour));
        }
    ImGui::PopClipRect();
    return hovered;
}

// dragDrop shows where a dragged panel will land, before or after the card
// nearest the mouse, and moves it there on release.
void App::dragDrop() {
    if (dragging_.empty()) return;
    const Palette& p = Colours();
    ImVec2 m = ImGui::GetMousePos();
    const std::pair<std::string, ImRect>* target = nullptr;
    const ImRect* dragged = nullptr;
    float best = FLT_MAX;
    for (const auto& c : cardRects_) {
        if (c.first == dragging_) dragged = &c.second;
        float dx = std::max({c.second.Min.x - m.x, 0.0f, m.x - c.second.Max.x});
        float dy = std::max({c.second.Min.y - m.y, 0.0f, m.y - c.second.Max.y});
        if (dx * dx + dy * dy < best) best = dx * dx + dy * dy, target = &c;
    }
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    if (dragged) fg->AddRectFilled(dragged->Min, dragged->Max, u32(fade(p.bg, 0.6f)));
    bool after = false;
    if (target) {
        const ImRect& r = target->second;
        after = m.y > (r.Min.y + r.Max.y) / 2;
        float y = after ? r.Max.y + 4 * scale_ : r.Min.y - 4 * scale_;
        float t = std::max(2.0f, std::round(2 * scale_));
        fg->AddRectFilled(ImVec2(r.Min.x, y - t / 2), ImVec2(r.Max.x, y + t / 2), u32(p.accent));
    }
    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;

    // Dropped.
    if (target) {
        std::vector<std::string> order;
        for (const auto& s : panels()) order.push_back(s.monitor);
        config_.order = Move(order, dragging_, target->first, after);
        SaveConfig(config_);
    }
    dragging_.clear();
}

// summary lays stats out as tiles of label, value and detail, flowing onto
// more lines when they don't fit in width.
// chips lays stats out as small blocks filled with their tone's colour:
// the label (which may be several lines) above the value and any detail
// below, all one size so they line up. If they nearly fit on one line,
// they narrow to do so, shortening details that are too wide, though a chip
// whose label or value wouldn't fit keeps its own width; if labels or
// values would still be cut short, they stay on one line at their full
// width, which scrolls sideways with the mouse wheel past any lead chips
// at its start. A lead chip
// has no block, just its label and value on one line, as wide as they
// are, with more room after it.
bool App::chips(const std::vector<Stat>& stats, float width, bool live, bool grid) {
    if (stats.empty()) return false;
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 pad(6 * scale_, 4 * scale_);
    float gap = 4 * scale_;
    float leadGap = 10 * scale_;

    // One size for all, from the widest and tallest of each part. need is
    // what each chip's label and value take: a chip that can't fit them
    // in the shared width gets its own, e.g. a five-figure day by the
    // watchlist's percentages.
    float w = 0, labelH = 0, valueH = 0, detailH = 0;
    float beside = 0;  // the widest label or value with an icon by it
    // Chips with price lines (the watchlist) put the label and value on
    // one line, the line under them, on a plain block.
    const bool sparks = std::any_of(stats.begin(), stats.end(), [](const Stat& s) { return !s.lead && s.HasSpark(); });
    const float sparkH = std::round((grid ? 40 : 18) * scale_), sparkGap = std::round(3 * scale_);
    const float tagSize = std::round(fonts_.caption->FontSize * 0.72f), tagGap = std::round(3 * scale_);
    auto tagWidth = [&](const Stat& s) {
        if (s.tag.empty()) return 0.0f;
        return fonts_.caption->CalcTextSizeA(tagSize, FLT_MAX, 0, TagText(s.tag).c_str()).x + tagGap;
    };
    bool icons = false;
    std::vector<float> need(stats.size());
    std::vector<float> own(stats.size());  // a lead chip's width, else 0
    float fixed = 0;                       // the lead chips' together
    size_t leads = 0;
    for (size_t i = 0; i < stats.size(); i++) {
        const Stat& s = stats[i];
        ImGui::PushFont(fonts_.caption);
        ImVec2 l = ImGui::CalcTextSize(s.label.c_str());
        if (s.lead) {
            labelH = std::max(labelH, l.y);
            ImGui::PopFont();
            ImGui::PushFont(fonts_.heading);
            ImVec2 v = ImGui::CalcTextSize(s.value.c_str());
            if (!s.value.empty()) valueH = std::max(valueH, v.y);
            ImGui::PopFont();
            own[i] = std::min(l.x + gap * 1.5f + v.x, width);
            fixed += own[i], leads++;
            continue;
        }
        w = std::max(w, l.x);
        need[i] = l.x;
        if (!s.label.empty()) labelH = std::max(labelH, l.y);  // none at all: no line for them
        if (!s.detail.empty()) {
            ImVec2 d = ImGui::CalcTextSize(s.detail.c_str());
            w = std::max(w, d.x);
            detailH = std::max(detailH, d.y);
        }
        ImGui::PopFont();
        ImGui::PushFont(fonts_.heading);
        ImVec2 v = ImGui::CalcTextSize(s.value.c_str());
        w = std::max(w, v.x);
        need[i] = std::max(need[i], v.x);
        if (sparks) {
            float line = l.x + gap * 2 + v.x + tagWidth(s);
            w = std::max(w, line);
            need[i] = std::max(need[i], line);
        }
        // An icon, if any, goes right of the label and value, as tall as
        // both if there's room, as tall as the value at least.
        if (IsWeatherIcon(s.icon)) {
            icons = true;
            ImGui::PushFont(fonts_.caption);
            beside = std::max({beside, v.x, ImGui::CalcTextSize(s.label.c_str()).x});
            ImGui::PopFont();
            w = std::max(w, v.x + gap + v.y * 1.2f);
            need[i] = std::max(need[i], v.x + gap + v.y * 1.2f);
        }
        if (!s.value.empty()) valueH = std::max(valueH, v.y);
        ImGui::PopFont();
    }
    if (icons) w = std::max(w, beside + gap + labelH + valueH);
    w += pad.x * 2;
    const size_t n = stats.size();
    // The room after each chip.
    std::vector<float> after(n, gap);
    float gaps = 0;
    for (size_t i = 0; i < n; i++) {
        if (stats[i].lead && i + 1 < n) after[i] += leadGap;
        if (i + 1 < n) gaps += after[i];
    }
    for (size_t i = 0; i < n; i++) need[i] = own[i] > 0 ? own[i] : std::min(need[i] + pad.x * 2, width);
    const size_t shared = n - leads;  // the chips sharing a width
    float oneRow = shared > 0 ? (width - gaps - fixed) / float(shared) : width;
    // Each chip's width: the shared one, or its own if it needs more.
    std::vector<float> ws(n);
    for (size_t i = 0; i < n; i++) ws[i] = own[i] > 0 ? own[i] : std::min(w, width);
    float natural = gaps;
    for (float x : ws) natural += x;
    if (!grid && natural > width + 0.5f && shared > 0 && oneRow > 0) {
        // All on one row: the chips that need more than an equal share
        // take it, and the rest share what's left. Short ones (the
        // dailies' "W", "C") can go narrow, as long as each still fits.
        float share = oneRow;
        for (size_t pass = 0; pass < n; pass++) {
            float taken = 0;
            size_t wide = 0;
            for (size_t i = 0; i < n; i++)
                if (own[i] == 0 && need[i] > share) taken += need[i], wide++;
            if (wide == shared) break;
            float next = (width - gaps - fixed - taken) / float(shared - wide);
            if (next == share) break;
            share = next;
        }
        // If that still leaves a label or value cut short, they flow onto
        // more lines at their full width instead.
        float total = gaps + fixed;
        for (size_t i = 0; i < n; i++)
            if (own[i] == 0) total += std::max(share, need[i]);
        if (total <= width + 0.5f) {
            w = share;
            for (size_t i = 0; i < n; i++)
                if (own[i] == 0) ws[i] = std::max(share, need[i]);
        }
    }
    float h = sparks ? pad.y * 2 + valueH + sparkGap + sparkH + detailH : pad.y * 2 + labelH + valueH + detailH;
    float iconSize = std::round(std::clamp(w - pad.x * 2 - beside - gap, valueH * 1.2f, labelH + valueH));

    // Scrolling anyway, a few long labels (an index's full name) needn't
    // widen the rest: they share what most of them need, and longer ones
    // take their own.
    {
        float natural = 0;
        for (size_t i = 0; i < n; i++) natural += ws[i] + (i + 1 < n ? after[i] : 0);
        std::vector<float> needs;
        for (size_t i = 0; i < n; i++)
            if (own[i] == 0) needs.push_back(need[i]);
        if (!grid && natural > width + 0.5f && !needs.empty()) {
            std::sort(needs.begin(), needs.end());
            w = needs[(needs.size() - 1) * 4 / 5];
            for (size_t i = 0; i < n; i++)
                if (own[i] == 0) ws[i] = std::max(w, need[i]);
        }
    }

    // Where each chip goes, in one row; row[i] is whether chip i starts
    // one. A pixel out to the left: a faint block's edge looks further in
    // than the bright text it lines up with in other panels.
    ImVec2 origin = ImGui::GetCursorScreenPos();
    origin.x -= std::round(scale_);
    std::vector<ImVec2> at(n);
    std::vector<bool> row(n);
    float rowW = 0;
    if (grid) {
        // A grid (a panel's charts): as many columns as fit at the shared
        // width, stretched to fill the line, on as many rows as it takes.
        size_t cols = std::clamp<size_t>(size_t((width + gap) / (w + gap)), 1, n);
        float tw = std::floor((width - gap * float(cols - 1)) / float(cols));
        for (size_t i = 0; i < n; i++) {
            size_t r = i / cols, c = i % cols;
            ws[i] = tw;
            row[i] = c == 0;
            at[i] = ImVec2(origin.x + float(c) * (tw + gap), origin.y + float(r) * (h + gap));
        }
        rowW = width;  // it never scrolls
    }
    for (size_t i = 0; i < n && !grid; i++) {
        row[i] = rowW == 0;
        at[i] = ImVec2(origin.x + rowW, origin.y);
        rowW += ws[i] + (i + 1 < n ? after[i] : 0);
    }
    // Too wide for the line: they keep their size and the line scrolls
    // sideways, in a window of its own, with the wheel while it's hovered.
    // Lead chips at the start (the watchlist's day) stay put.
    const bool scroll = rowW > width + 0.5f;
    size_t pinned = 0;
    if (scroll)
        while (pinned < n && stats[pinned].lead) pinned++;
    const float pinW = pinned < n ? at[pinned].x - origin.x : 0;
    bool levels = std::any_of(stats.begin(), stats.end(), [](const Stat& s) { return s.hasLevel; });
    bool onLink = false;
    ImGui::BeginGroup();
    float shift = 0;  // where the scrolling chips are drawn, from where they'd be
    for (size_t i = 0; i < n; i++) {
        if (scroll && i == pinned) {
            ImGui::SetCursorScreenPos(at[i]);
            ImGui::BeginChild("##chips", ImVec2(width - pinW, h), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                                  ImGuiWindowFlags_NoScrollWithMouse);
            dl = ImGui::GetWindowDrawList();
            if (ImGui::IsWindowHovered()) {
                // Keep the wheel from the dashboard while it's ours;
                // Frame() gives it back once the chips aren't hovered.
                ImGuiIO& io = ImGui::GetIO();
                ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ChipsWheel);
                wheelHeld_ = ImGui::GetFrameCount();
                float step = (w + gap) * 2;
                ImGui::SetScrollX(ImGui::GetScrollX() - (io.MouseWheel + io.MouseWheelH) * step);
            }
            shift = ImGui::GetWindowPos().x - ImGui::GetScrollX() - at[i].x;
        }
        const Stat& s = stats[i];
        ImVec2 a(at[i].x + shift, at[i].y);
        float w = ws[i];
        ImVec4 tone = ToneColour(s.tone);
        bool coloured = s.tone == Tone::Good || s.tone == Tone::Bad || s.tone == Tone::Warn || s.tone == Tone::Accent || s.tone == Tone::Rain;
        if (s.lead) {
            // The value centred in the row's height, the label before it
            // on the same line, both resting on its bottom.
            float y = a.y + std::round((h - valueH) / 2);
            ImGui::PushFont(fonts_.caption);
            float labelW = ImGui::CalcTextSize(s.label.c_str()).x;
            ImGui::SetCursorScreenPos(ImVec2(a.x, y + std::round(valueH - labelH - valueH * 0.08f)));
            ImGui::TextColored(s.tone == Tone::Muted ? p.muted : p.text, "%s", s.label.c_str());
            ImGui::PopFont();
            ImGui::PushFont(fonts_.heading);
            ImGui::SetCursorScreenPos(ImVec2(a.x + labelW + gap * 1.5f, y));
            ImGui::TextColored(coloured ? tone : s.tone == Tone::Muted ? p.muted : p.text, "%s", s.value.c_str());
            ImGui::PopFont();
            ImGui::SetCursorScreenPos(a);
            ImGui::Dummy(ImVec2(w, h));
            continue;
        }
        // Plain blocks for price lines; otherwise no block, just a line
        // along the bottom in the tone's colour.
        if (sparks) {
            dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), u32(p.frame));
        } else {
            float t = std::round(2 * scale_);
            dl->AddRectFilled(ImVec2(a.x, a.y + h - t), ImVec2(a.x + w, a.y + h), u32(coloured ? tone : p.border));
        }
        if (live && !s.url.empty() && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, ImVec2(a.x + w, a.y + h))) {
            dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), u32(fade(p.text, 0.12f)));
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) OpenURL(s.url, s.open);
            onLink = true;
        }
        float inner = w - pad.x * 2;
        if (sparks) {
            // The label left and the value right on one line, resting on
            // the same bottom, a tag after the value, the line below.
            float y = a.y + pad.y;
            float tagW = tagWidth(s);
            ImGui::PushFont(fonts_.caption);
            ImGui::SetCursorScreenPos(ImVec2(a.x + pad.x, y + std::round(valueH - labelH - valueH * 0.08f)));
            ImGui::TextColored(s.tone == Tone::Muted ? p.muted : p.text, "%s", s.label.c_str());
            ImGui::PopFont();
            ImGui::PushFont(fonts_.heading);
            float valueW = ImGui::CalcTextSize(s.value.c_str()).x;
            ImGui::SetCursorScreenPos(ImVec2(a.x + w - pad.x - tagW - valueW, y));
            ImGui::TextColored(coloured ? tone : s.tone == Tone::Muted ? p.muted : p.text, "%s", s.value.c_str());
            ImGui::PopFont();
            if (tagW > 0) {
                float tagY = y + valueH - valueH * 0.12f - tagSize;
                dl->AddText(fonts_.caption, tagSize, ImVec2(a.x + w - pad.x - tagW + tagGap, std::round(tagY)), u32(p.muted),
                            TagText(s.tag).c_str());
            }
            if (s.HasSpark()) sparkChart(s.spark, ImVec2(a.x + pad.x, y + valueH + sparkGap), ImVec2(inner, sparkH), scale_);
            if (!s.detail.empty()) {
                ImGui::PushFont(fonts_.caption);
                ImGui::SetCursorScreenPos(ImVec2(a.x + pad.x, y + valueH + sparkGap + sparkH));
                ImGui::TextColored(p.muted, "%s", fitLines(s.detail, inner).c_str());
                ImGui::PopFont();
            }
            ImGui::SetCursorScreenPos(a);
            ImGui::Dummy(ImVec2(w, h));
            continue;
        }
        if (levels) {
            // The levels as one faint chart behind the row: through the
            // middle of each block at its own level, and at each edge
            // halfway to its neighbour's.
            auto lv = [&](size_t j) { return stats[j].level; };
            float mid = lv(i);
            float left = row[i] ? mid : (lv(i - 1) + mid) / 2;
            float right = i + 1 == n || row[i + 1] ? mid : (lv(i + 1) + mid) / 2;
            constexpr int steps = 10;
            ImVec2 pts[steps * 2 + 1];
            for (int k = 0; k <= steps * 2; k++) {
                float u = float(k) / (steps * 2);
                float from = k <= steps ? left : mid, to = k <= steps ? mid : right;
                float e = (1 - std::cos(float(k <= steps ? k : k - steps) / steps * 3.14159265f)) / 2;  // eased
                pts[k] = ImVec2(a.x + u * w, a.y + h - (from + (to - from) * e) * h);
            }
            ImU32 fill = u32(fade(p.rain, 0.13f)), line = u32(fade(p.rain, 0.5f));
            float thick = 1.25f * scale_, floor = a.y + h - thick / 2;
            for (int k = 0; k < steps * 2; k++) {
                ImVec2 q0 = pts[k], q1 = pts[k + 1];
                if (q0.y < a.y + h - 0.5f || q1.y < a.y + h - 0.5f) {
                    ImVec2 quad[4] = {q0, q1, ImVec2(q1.x, a.y + h), ImVec2(q0.x, a.y + h)};
                    dl->AddConvexPolyFilled(quad, 4, fill);
                }
                // At 0% the line still shows, along the bottom.
                q0.y = std::min(q0.y, floor), q1.y = std::min(q1.y, floor);
                dl->AddLine(q0, q1, line, thick);
            }
        }
        ImGui::PushFont(fonts_.caption);
        ImGui::SetCursorScreenPos(ImVec2(a.x + pad.x, a.y + pad.y));
        ImGui::TextColored(s.tone == Tone::Muted ? p.muted : p.text, "%s", fitLines(s.label, inner).c_str());
        ImGui::PopFont();
        bool icon = IsWeatherIcon(s.icon);
        ImGui::PushFont(fonts_.heading);
        ImGui::SetCursorScreenPos(ImVec2(a.x + pad.x, a.y + pad.y + labelH));
        ImGui::TextColored(coloured ? tone : s.tone == Tone::Muted ? p.muted : p.text, "%s",
                           fit(s.value, inner - (icon ? iconSize + gap : 0)).c_str());
        ImGui::PopFont();
        if (icon) weatherIcon(s.icon, ImVec2(a.x + w - pad.x - iconSize, a.y + pad.y + labelH + valueH - iconSize), iconSize);
        if (!s.detail.empty()) {
            ImGui::PushFont(fonts_.caption);
            ImGui::SetCursorScreenPos(ImVec2(a.x + pad.x, a.y + pad.y + labelH + valueH));
            ImGui::TextColored(p.muted, "%s", fitLines(s.detail, inner).c_str());
            ImGui::PopFont();
        }
        // The block itself, for the group's size.
        ImGui::SetCursorScreenPos(a);
        ImGui::Dummy(ImVec2(w, h));
    }
    if (scroll && pinned < n) ImGui::EndChild();
    ImGui::EndGroup();
    return onLink;
}

// slimStats is a summary on one slim line, for the ultra compact layout:
// each stat's label then its value, without details; as chips, each is
// underlined in its tone's colour, or a plain block with a small price
// line after the value when it has one. What doesn't fit is cut
// short, then left out with a count. With live, ones with a URL open it
// when clicked; it returns whether the mouse is over one.
bool App::slimStats(const std::vector<Stat>& stats, float width, bool asChips, bool live) {
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    float padX = (asChips ? 5 : 0) * scale_, padY = 2 * scale_;
    float gap = (asChips ? 3 : 16) * scale_, inner = 4 * scale_;
    ImGui::PushFont(fonts_.body);
    float lineH = ImGui::GetTextLineHeight();
    ImGui::PopFont();
    float h = std::round(lineH + padY * 2);
    float x = 0;
    bool onLink = false;
    ImGui::BeginGroup();
    for (size_t i = 0; i < stats.size(); i++) {
        const Stat& st = stats[i];
        bool icon = IsWeatherIcon(st.icon);
        ImGui::PushFont(fonts_.caption);
        float labelW = st.label.empty() ? 0 : ImGui::CalcTextSize(st.label.c_str()).x;
        ImGui::PopFont();
        ImGui::PushFont(fonts_.body);
        std::string value = st.hasBrief ? st.brief : st.value;
        float valueW = value.empty() ? 0 : ImGui::CalcTextSize(value.c_str()).x;
        float between = labelW > 0 && (valueW > 0 || icon) ? inner : 0;
        float iconW = icon ? lineH + inner : 0;
        // A tag, small, and a price line, after the value.
        bool spark = asChips && !st.lead && st.HasSpark();
        float tagSize = std::round(fonts_.caption->FontSize * 0.72f);
        std::string tag = st.tag.empty() ? "" : TagText(st.tag);
        float tagW = tag.empty() ? 0 : fonts_.caption->CalcTextSizeA(tagSize, FLT_MAX, 0, tag.c_str()).x + 3 * scale_;
        float sparkW = spark ? std::round(40 * scale_) + inner : 0;
        iconW += tagW + sparkW;
        float w = padX * 2 + labelW + between + valueW + iconW;
        float room = width - x;
        if (w > room) {
            // Cut the value short if that leaves something to read; else
            // say how many more there are and stop.
            float valueRoom = room - (padX * 2 + labelW + between + iconW);
            if (valueW > 0 && valueRoom >= 40 * scale_) {
                value = fit(value, valueRoom);
                valueW = ImGui::CalcTextSize(value.c_str()).x;
                w = padX * 2 + labelW + between + valueW + iconW;
            } else {
                ImGui::PopFont();
                ImGui::PushFont(fonts_.caption);
                std::string more = "+" + std::to_string(stats.size() - i);
                ImGui::SetCursorScreenPos(ImVec2(origin.x + x, origin.y + std::round((h - ImGui::GetTextLineHeight()) / 2)));
                mutedText(more);
                ImGui::PopFont();
                break;
            }
        }
        ImGui::PopFont();
        ImVec2 a(origin.x + x, origin.y), z(a.x + w, a.y + h);
        ImVec4 tone = ToneColour(st.tone);
        bool coloured = st.tone == Tone::Good || st.tone == Tone::Bad || st.tone == Tone::Warn || st.tone == Tone::Accent || st.tone == Tone::Rain;
        if (asChips && !st.lead) {
            if (spark) {
                dl->AddRectFilled(a, z, u32(p.frame));
            } else {
                float t = std::round(2 * scale_);
                dl->AddRectFilled(ImVec2(a.x, z.y - t), z, u32(coloured ? tone : p.border));
            }
        }
        if (live && !st.url.empty() && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, z)) {
            dl->AddRectFilled(a, z, u32(fade(p.text, 0.12f)));
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) OpenURL(st.url, st.open);
            onLink = true;
        }
        float tx = a.x + padX;
        if (labelW > 0) {
            ImGui::PushFont(fonts_.caption);
            float y = a.y + std::round((h - ImGui::GetTextLineHeight()) / 2);
            ImGui::SetCursorScreenPos(ImVec2(tx, y));
            // Chips' labels are what they're about (a ticker), so not muted.
            ImGui::TextColored(asChips && st.tone != Tone::Muted ? p.text : p.muted, "%s", st.label.c_str());
            ImGui::PopFont();
            tx += labelW + between;
        }
        if (valueW > 0) {
            ImGui::PushFont(fonts_.body);
            ImGui::SetCursorScreenPos(ImVec2(tx, a.y + padY));
            ImGui::TextColored(coloured || !asChips ? tone : st.tone == Tone::Muted ? p.muted : p.text, "%s", value.c_str());
            ImGui::PopFont();
            tx += valueW + (tagW > 0 ? 3 * scale_ : inner);
        }
        if (tagW > 0) {
            dl->AddText(fonts_.caption, tagSize, ImVec2(tx, std::round(a.y + padY + lineH * 0.88f - tagSize)), u32(p.muted), tag.c_str());
            tx += tagW - 3 * scale_ + inner;
        }
        if (spark) {
            float sh = std::round(lineH * 0.7f);
            sparkChart(st.spark, ImVec2(tx, a.y + std::round((h - sh) / 2)), ImVec2(sparkW - inner, sh), scale_);
            tx += sparkW;
        }
        if (icon) weatherIcon(st.icon, ImVec2(tx, a.y + padY), lineH);
        ImGui::SetCursorScreenPos(a);
        ImGui::Dummy(ImVec2(w, h));
        x += w + gap;
    }
    ImGui::EndGroup();
    return onLink;
}

void App::summary(const std::vector<Stat>& stats, float width) {
    const Palette& p = Colours();
    // Bars keep their details for a tooltip.
    bool details = std::any_of(stats.begin(), stats.end(), [](const Stat& s) { return !s.bar && !s.detail.empty(); });
    float spacing = 24 * scale_;
    // A bar tile is one line: its label, the bar, then its value.
    float barMin = std::round(48 * scale_), barH = std::max(4.0f, std::round(5 * scale_)), barGap = 6 * scale_;
    float groupGap = 12 * scale_;  // the extra room before a new group
    // A summary of nothing but bars (Claude's limits) shares the line
    // between them, so they run across rather than sit stubby.
    float barShare = 0;
    if (std::all_of(stats.begin(), stats.end(), [](const Stat& s) { return s.bar && s.hasLevel; }) && !stats.empty()) {
        float n = float(stats.size());
        barShare = std::min(std::floor((width - spacing * (n - 1)) / n), std::round(280 * scale_));
    }
    ImVec2 origin = ImGui::GetCursorScreenPos();
    // lineH is the current line's height since its group began; a group
    // that runs out of room carries on under itself from groupX (the
    // drives, on the right of This PC), and bottom is the lowest yet.
    float x = 0, y = 0, lineH = 0, groupX = 0, bottom = 0;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::BeginGroup();
    for (size_t i = 0; i < stats.size(); i++) {
        const Stat& s = stats[i];
        ImGui::PushFont(fonts_.caption);
        std::string label = fit(s.label, width), detail = fit(s.detail, width);
        float labelW = ImGui::CalcTextSize(label.c_str()).x;
        float w = s.bar ? labelW
                        : std::max({labelW, ImGui::CalcTextSize(detail.c_str()).x, ImGui::CalcTextSize(s.widestDetail.c_str()).x});
        float captionH = ImGui::GetTextLineHeight();
        std::string value = fit(s.value, width);
        // The room for the value, kept for its widest so the bar holds still.
        float valueW = std::max(ImGui::CalcTextSize(value.c_str()).x, ImGui::CalcTextSize(s.widestValue.c_str()).x);
        if (s.bar) w = labelW + barGap + barMin + barGap + valueW;
        ImGui::PopFont();
        ImGui::PushFont(fonts_.heading);
        float valueH = ImGui::GetTextLineHeight();
        if (!s.bar) w = std::max({w, ImGui::CalcTextSize(value.c_str()).x, ImGui::CalcTextSize(s.widestValue.c_str()).x});
        ImGui::PopFont();
        w = std::max(w, barShare);
        // Room kept for figures that change, short of the whole line.
        w = std::min(w, width);

        bool group = s.group && x > 0;
        if (x > 0 && x + (group ? groupGap : 0) + w > width) {
            if (!group && groupX > 0 && groupX + w <= width) {
                x = groupX, y += lineH + 4 * scale_, lineH = 0;
            } else {
                x = 0, y = bottom + 4 * scale_, lineH = 0, groupX = 0, group = false;
            }
        }
        if (group) {
            // A faint rule midway between the groups.
            float rx = std::round(origin.x + x - spacing / 2 + groupGap / 2);
            float h = captionH + valueH + (details ? captionH : 0);
            dl->AddLine(ImVec2(rx, origin.y + y + 2 * scale_), ImVec2(rx, origin.y + y + h - 2 * scale_), u32(p.border),
                        std::max(1.0f, std::round(scale_)));
            x += groupGap;
            groupX = x, lineH = 0;
        }
        ImVec2 at(origin.x + x, origin.y + y);
        ImGui::SetCursorScreenPos(at);
        ImGui::BeginGroup();
        if (s.bar) {
            // The label, the bar, then the value right-aligned in the
            // tile; how full in the accent normally, the tone's colour as
            // it fills up. The detail (when it resets) is for a closer
            // look: a tooltip.
            ImGui::PushFont(fonts_.caption);
            mutedText(label);
            float vw = ImGui::CalcTextSize(value.c_str()).x;
            ImGui::SetCursorScreenPos(ImVec2(at.x + w - vw, at.y));
            ImGui::TextColored(ToneColour(s.tone), "%s", value.c_str());
            ImGui::PopFont();
            float bx = at.x + labelW + barGap, bw = w - labelW - valueW - barGap * 2;
            float by = std::round(at.y + (captionH - barH) / 2);
            ImVec4 fill = s.tone == Tone::Warn || s.tone == Tone::Bad ? ToneColour(s.tone)
                          : s.tone == Tone::Muted                     ? p.muted
                                                                      : p.accent;
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + barH), u32(p.frame));
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + std::round(bw * s.level), by + barH), u32(fill));
            ImGui::SetCursorScreenPos(at);
            ImGui::Dummy(ImVec2(w, captionH));
            if (!detail.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
                ImGui::SetTooltip("%s", s.detail.c_str());
            ImGui::EndGroup();
            lineH = std::max(lineH, ImGui::GetItemRectSize().y);
            bottom = std::max(bottom, y + ImGui::GetItemRectSize().y);
            x += w + spacing;
            continue;
        }
        ImGui::PushFont(fonts_.caption);
        mutedText(label);
        ImGui::PopFont();
        ImGui::PushFont(fonts_.heading);
        ImGui::TextColored(ToneColour(s.tone), "%s", value.c_str());
        ImGui::PopFont();
        if (details) {
            ImGui::PushFont(fonts_.caption);
            mutedText(detail.empty() ? " " : detail);
            ImGui::PopFont();
        }
        ImGui::EndGroup();
        lineH = std::max(lineH, ImGui::GetItemRectSize().y);
        bottom = std::max(bottom, y + ImGui::GetItemRectSize().y);
        x += w + spacing;
    }
    ImGui::EndGroup();
}

// chipsBlock draws a stats block as a grid of chips (the watchlist's
// charts) under its title, with buttons on the right of the title's line
// to switch every chip between its views (Today, 1W, 1M), remembered for
// the panel.
void App::chipsBlock(const std::string& monitor, const Block& b) {
    const Palette& p = Colours();
    size_t& view = chipView_[monitor];
    if (view >= b.views.size()) view = 0;
    float width = ImGui::GetContentRegionAvail().x;
    ImGui::PushFont(fonts_.caption);
    ImVec2 top = ImGui::GetCursorScreenPos();
    float lineH = ImGui::GetTextLineHeight() + 4 * scale_;
    if (!b.title.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + 2 * scale_));
        ImGui::TextColored(p.blockTitle, "%s", b.title.c_str());
    }
    if (b.views.size() > 1) {
        // Small buttons, the chosen one filled, at the right.
        float padX = 8 * scale_, total = 0;
        for (const auto& v : b.views) total += ImGui::CalcTextSize(v.label.c_str()).x + padX * 2;
        float x = top.x + width - total;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (size_t i = 0; i < b.views.size(); i++) {
            const std::string& label = b.views[i].label;
            float w = ImGui::CalcTextSize(label.c_str()).x + padX * 2;
            ImVec2 a(x, top.y), z(x + w, top.y + lineH);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(int(i));
            bool clicked = ImGui::InvisibleButton("##view", ImVec2(w, lineH));
            bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            if (clicked) view = i;
            if (i == view) dl->AddRectFilled(a, z, u32(p.frame));
            else if (hovered) dl->AddRectFilled(a, z, u32(p.hover));
            if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            dl->AddText(ImVec2(x + padX, top.y + 2 * scale_), u32(i == view ? p.text : p.muted), label.c_str());
            x += w;
        }
    }
    ImGui::PopFont();
    bool header = !b.title.empty() || b.views.size() > 1;
    ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + (header ? lineH + 4 * scale_ : 0)));
    const std::vector<Stat>& stats = b.views.empty() ? b.stats : b.views[view].stats;
    if (chips(stats, width, true, true)) linkHovered = true;
}

void App::block(const std::string& monitor, const Block& b) {
    if (!b.title.empty() && b.type != "stats") {
        ImGui::PushFont(fonts_.caption);
        ImGui::TextColored(Colours().blockTitle, "%s", b.title.c_str());
        ImGui::PopFont();
    }
    if (b.type == "stats" && b.chips) chipsBlock(monitor, b);
    else if (b.type == "stats") stats(b);
    else if (b.type == "table") table(monitor, b);
    else if (b.type == "list") list(b);
    else if (b.type == "checklist") checklist(monitor, b);
    else if (b.type == "media") mediaBlock(b);
    else if (!b.text.empty()) wrapped(b.text, Colours().text);
}

// mediaBlock draws what's playing: the cover, the track, a progress bar
// that moves on between readings, and previous, play/pause and next.
void App::mediaBlock(const Block& b) {
    if (b.items.empty()) return;
    const Item& it = b.items[0];
    const Media& m = b.media;
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float art = 76 * scale_, gap = 12 * scale_;

    ImVec2 at = ImGui::GetCursorScreenPos();
    float avail = ImGui::GetContentRegionAvail().x;
    ImVec2 to(at.x + art, at.y + art);
    if (const Texture* t = images_->Get(it.image)) {
        // Crop to a square rather than squash.
        float ta = float(t->width) / float(t->height);
        ImVec2 uv0(0, 0), uv1(1, 1);
        if (ta > 1) uv0.x = (1 - 1 / ta) / 2, uv1.x = 1 - uv0.x;
        else uv0.y = (1 - ta) / 2, uv1.y = 1 - uv0.y;
        dl->AddImage((ImTextureID)(intptr_t)t->srv, at, to, uv0, uv1);
    } else {
        dl->AddRectFilled(at, to, u32(p.frame));
    }
    ImGui::Dummy(ImVec2(art, art));
    ImGui::SameLine(0, gap);

    float w = avail - art - gap;
    ImGui::BeginGroup();
    ImGui::PushFont(fonts_.heading);
    ImGui::TextUnformatted(fit(it.title, w).c_str());
    ImGui::PopFont();
    if (!it.subtitle.empty()) ImGui::TextUnformatted(fit(it.subtitle, w).c_str());
    ImGui::PushFont(fonts_.caption);
    if (!it.detail.empty()) mutedText(fit(it.detail, w));

    // Progress, moved on by the time since Windows last said where it was.
    if (m.duration > 0) {
        double now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        double pos = std::clamp(m.position + (m.playing ? now - m.asOf : 0), 0.0, m.duration);
        std::string times = FormatTime(pos) + " / " + FormatTime(m.duration);
        float tw = ImGui::CalcTextSize(times.c_str()).x;
        float barW = std::max(w - tw - gap, 20 * scale_);
        ImVec2 bar = ImGui::GetCursorScreenPos();
        float y = std::round(bar.y + ImGui::GetTextLineHeight() / 2);
        float h = std::max(2.0f, std::round(3 * scale_));
        dl->AddRectFilled(ImVec2(bar.x, y - h / 2), ImVec2(bar.x + barW, y + h / 2), u32(p.frame));
        dl->AddRectFilled(ImVec2(bar.x, y - h / 2), ImVec2(bar.x + barW * float(pos / m.duration), y + h / 2),
                          u32(m.playing ? p.accent : p.muted));
        ImGui::Dummy(ImVec2(barW, ImGui::GetTextLineHeight()));
        ImGui::SameLine(0, gap);
        mutedText(times);
    }
    ImGui::PopFont();

    // Controls, flat and dim until hovered, like refresh.
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, p.muted);
    ImGui::PushID(m.id.c_str());  // several sessions can be showing
    auto control = [&](const char* glyph, bool enabled, MediaCommand c, const char* tip) {
        ImGui::BeginDisabled(!enabled);
        if (ImGui::Button(glyph)) media_->Command(c, m.id);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        ImGui::EndDisabled();
    };
    control(icon::Previous, m.canPrevious, MediaCommand::Previous, "Previous");
    ImGui::SameLine(0, 2 * scale_);
    control(m.playing ? icon::Pause : icon::Play, m.canToggle, MediaCommand::TogglePlay, m.playing ? "Pause" : "Play");
    ImGui::SameLine(0, 2 * scale_);
    control(icon::Next, m.canNext, MediaCommand::Next, "Next");
    ImGui::PopID();
    ImGui::PopStyleColor(2);
    ImGui::EndGroup();
}

// checklist draws items with checkboxes (or, for a switches block, as
// tiles: see switchTile), up, down and delete buttons on
// the one under the mouse (as the block has them), and a box for new
// items if the block takes them. Items with a slider or colour (lights)
// get them in a column after the titles, and no up and down buttons. Each
// change is sent to the monitor as an action; ticks, slider values and
// colours show at once, ahead of the server's snapshot.
void App::checklist(const std::string& monitor, const Block& b) {
    if (b.buttons) return checklistButtons(monitor, b);
    const Palette& p = Colours();
    const ImGuiStyle& st = ImGui::GetStyle();
    auto act = [&](nlohmann::json action) { client_->Act(monitor, action.dump()); };
    float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    ImGui::PushFont(fonts_.caption);
    float bw = ImGui::CalcTextSize(icon::Close).x + st.FramePadding.x * 2;
    ImGui::PopFont();
    // Items with controls lose their up and down buttons.
    auto buttonsFor = [&](const Item& it) {
        bool controls = it.slider.present || it.colour.present;
        return (b.movable && !controls ? 2 : 0) + (b.noDelete ? 0 : 1);
    };
    // The titles' column, when any item has controls: as wide as the
    // longest, up to 45% of the row.
    float titleW = 0;
    for (const Item& it : b.items)
        if (it.slider.present || it.colour.present) titleW = std::max(titleW, 1.0f);
    if (titleW > 0) {
        for (const Item& it : b.items) titleW = std::max(titleW, ImGui::CalcTextSize(it.title.c_str()).x);
        titleW = std::min(titleW, ImGui::GetContentRegionAvail().x * 0.45f);
    }
    double now = ImGui::GetTime();

    for (const Item& it : b.items) {
        ImGui::PushID(it.id.c_str());
        std::string key = monitor + "/" + it.id;
        bool done = it.done;
        if (auto t = ticked_.find(key); t != ticked_.end() && now - t->second.second < 10)
            done = t->second.first;
        bool controls = it.slider.present || it.colour.present;
        int buttons = buttonsFor(it);
        float bsw = buttons * bw;  // the hover buttons' width

        if (b.switches) {
            switchTile(monitor, key, it, done, right - ImGui::GetCursorScreenPos().x, titleW);
            ImGui::PopID();
            continue;
        }
        ImVec2 rowMin = ImGui::GetCursorScreenPos();
        bool toggle = false;
        bool v = done;
        if (ImGui::Checkbox("##done", &v)) toggle = true;
        ImGui::SameLine();
        ImVec4 titleColour = done ? p.muted : it.tone == Tone::None ? p.text : ToneColour(it.tone);
        if (controls) {
            // One line, cut to the column, so the controls line up.
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(titleColour, "%s", fit(it.title, titleW).c_str());
        } else {
            // The text wraps short of the buttons, and clicking it ticks
            // the box too.
            ImGui::PushTextWrapPos(right - bsw - st.ItemSpacing.x - ImGui::GetWindowPos().x);
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(titleColour, "%s", it.title.c_str());
            ImGui::PopTextWrapPos();
        }
        ImVec2 textMin = ImGui::GetItemRectMin(), textMax = ImGui::GetItemRectMax();
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemClicked()) toggle = true;
        if (done && textMax.y - textMin.y < ImGui::GetTextLineHeight() * 1.5f) {
            float y = std::round((textMin.y + textMax.y) / 2);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(textMin.x, y), ImVec2(textMax.x, y), u32(p.muted));
        }
        ImVec2 next = ImGui::GetCursorScreenPos();
        float rowBottom = std::max(textMax.y, ImGui::GetItemRectMax().y);
        if (controls) {
            float x = textMin.x + titleW + st.ItemSpacing.x * 2;
            itemControls(monitor, key, it, done, ImVec2(x, rowMin.y), right - bsw - x, rowBottom - rowMin.y);
            ImGui::SetCursorScreenPos(next);
        }

        // Allowing for an active item keeps the button there while it's
        // held, so the click completes.
        if (buttons > 0 && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
            ImGui::IsMouseHoveringRect(rowMin, ImVec2(right, rowBottom))) {
            ImGui::PushFont(fonts_.caption);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, p.muted);
            float x = right - bsw;
            auto button = [&](const char* glyph, const char* id, const std::string& hint, const char* fallback) {
                ImGui::SetCursorScreenPos(ImVec2(x, rowMin.y));
                x += bw;
                bool clicked = ImGui::Button((std::string(glyph) + id).c_str(), ImVec2(bw, 0));
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", hint.empty() ? fallback : hint.c_str());
                return clicked;
            };
            // Ticked items stay in the order they were ticked.
            if (b.movable && !controls) {
                ImGui::BeginDisabled(done);
                if (button(icon::Up, "##up", b.upHint, "Move up")) act({{"type", "move"}, {"id", it.id}, {"text", "up"}});
                if (button(icon::Down, "##down", b.downHint, "Move down")) act({{"type", "move"}, {"id", it.id}, {"text", "down"}});
                ImGui::EndDisabled();
            }
            if (!b.noDelete && button(icon::Close, "##delete", b.deleteHint, "Delete")) act({{"type", "delete"}, {"id", it.id}});
            ImGui::PopStyleColor(2);
            ImGui::PopFont();
            ImGui::SetCursorScreenPos(next);
        }
        if (toggle) {
            ticked_[key] = {!done, ImGui::GetTime()};
            act({{"type", "toggle"}, {"id", it.id}});
        }
        ImGui::PopID();
    }
    if (b.items.empty()) mutedText("Nothing to do.");

    if (!b.addHint.empty()) {
        auto& buf = newItem_[monitor];
        ImGui::Dummy(ImVec2(0, 2 * scale_));
        ImGui::SetNextItemWidth(right - ImGui::GetCursorScreenPos().x);
        if (ImGui::InputTextWithHint("##add", b.addHint.c_str(), buf.data(), buf.size(),
                                     ImGuiInputTextFlags_EnterReturnsTrue)) {
            std::string text = buf.data();
            if (text.find_first_not_of(" \t") != std::string::npos) act({{"type", "add"}, {"text", text}});
            buf[0] = 0;
            ImGui::SetKeyboardFocusHere(-1);  // stay in the box for the next one
        }
    }
}

// checklistButtons draws a checklist's items as small buttons in a row,
// wrapping; in a switches block, lit (with a dot of the item's colour)
// while on. Clicking one ticks it, or turns a light on or off; a light's
// right-click opens its controls (brightness and colour), as a switch
// tile, in a popup.
void App::checklistButtons(const std::string& monitor, const Block& b) {
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    double now = ImGui::GetTime();
    ImVec2 start = ImGui::GetCursorScreenPos();
    float right = start.x + ImGui::GetContentRegionAvail().x;
    float gap = std::round(4 * scale_), padX = std::round(7 * scale_), dot = std::round(3 * scale_);
    ImGui::PushFont(fonts_.caption);
    float h = std::round(ImGui::GetTextLineHeight() + (slimBlock_ ? 2 : 6) * scale_);
    float x = start.x, y = start.y;
    // Switches whose names differ only by a number at the end (Hallway 1,
    // Hallway 2) are one joined button, the first half named in full, the
    // rest just a bulb (the full name in the tooltip); a little more room
    // between groups. A switch named just "Hallway" right before them (the
    // server's row for the whole room) heads the group.
    const size_t n = b.items.size();
    std::vector<bool> joined(n, false);
    std::vector<std::string> labels(n);
    std::vector<float> widths(n);
    float bulbW = b.switches ? ImGui::CalcTextSize(icon::Lightbulb).x : 0;
    float seam = std::max(1.0f, std::round(scale_)), groupGap = b.switches ? std::round(8 * scale_) : gap;
    for (size_t i = 0; i < n; i++) {
        const std::string& title = b.items[i].title;
        std::string group = b.switches ? SwitchGroup(title) : "";
        joined[i] = i > 0 && !group.empty() &&
                    (group == SwitchGroup(b.items[i - 1].title) || group == b.items[i - 1].title);
        labels[i] = joined[i] ? "" : title;
        widths[i] = joined[i] ? bulbW + 2 * padX
                              : ImGui::CalcTextSize(labels[i].c_str()).x + 2 * padX + (b.switches ? bulbW + padX / 2 : 0);
    }
    // Stacked (the side column's card): each group a line of its own, the
    // full width: its bulbs pinned to the right, the first taking the rest.
    bool stack = stackSwitches_ && b.switches;
    if (stack) {
        for (size_t i = 0; i < n; i++) {
            if (joined[i]) continue;
            float rest = 0;
            for (size_t j = i + 1; j < n && joined[j]; j++) rest += seam + widths[j];
            widths[i] = right - start.x - rest;
        }
    }
    for (size_t i = 0; i < n; i++) {
        const Item& it = b.items[i];
        ImGui::PushID(it.id.c_str());
        std::string key = monitor + "/" + it.id;
        bool done = it.done;
        if (auto t = ticked_.find(key); t != ticked_.end() && now - t->second.second < 10) done = t->second.first;
        bool on = b.switches ? !done : done;
        std::string colour = it.colour.value;
        if (auto c = colourSet_.find(key); c != colourSet_.end() && now - c->second.second < 10) colour = c->second.first;
        float rgb[3];
        bool hasColour = ParseHexColour(colour, rgb) && b.switches && on;
        // Switches get a bulb: lit in the light's colour (or a warm white)
        // while on, grey while off.
        float w = widths[i] + (!b.switches && hasColour ? 2 * dot + padX / 2 : 0);
        bool last = i + 1 == n || !joined[i + 1];
        if (joined[i]) {
            x += seam - gap;  // up against the one before
        } else if (stack) {
            if (i > 0) x = start.x, y += h + gap;
        } else {
            if (i > 0) x += groupGap - gap;
            // A group wraps whole.
            float groupW = w;
            for (size_t j = i + 1; j < n && joined[j]; j++) groupW += seam + widths[j];
            if (x > start.x && x + groupW > right) {
                x = start.x;
                y += h + gap;
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        if (ImGui::InvisibleButton("##light", ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft | (b.switches ? ImGuiButtonFlags_MouseButtonRight : 0))) {
            if (b.switches && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
                ImGui::OpenPopup("##controls");
            } else {
                ticked_[key] = {!done, now};
                client_->Act(monitor, nlohmann::json{{"type", "toggle"}, {"id", it.id}}.dump());
                done = !done;
                on = !on;
            }
        }
        bool hovered = ImGui::IsItemHovered();
        if (hovered) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            localHovered_ = true;  // a click here isn't for the panel
        }
        ImVec2 a(x, y), z(x + w, y + h);
        ImDrawFlags corners = joined[i] && !last ? ImDrawFlags_RoundCornersNone
                              : joined[i]        ? ImDrawFlags_RoundCornersRight
                              : !last            ? ImDrawFlags_RoundCornersLeft
                                                 : ImDrawFlags_RoundCornersAll;
        dl->AddRectFilled(a, z, u32(hovered ? p.hover : p.frame), std::round(3 * scale_), corners);
        float tx = x + padX;
        if (b.switches) {
            ImVec4 lit = hasColour ? ImVec4(rgb[0], rgb[1], rgb[2], 1) : ImVec4(1.0f, 0.84f, 0.55f, 1);
            if (labels[i].empty()) tx = std::round(x + (w - bulbW) / 2);  // a bulb alone, centred
            dl->AddText(ImVec2(tx, std::round(y + (h - ImGui::GetTextLineHeight()) / 2)), u32(on ? lit : fade(p.muted, 0.6f)),
                        icon::Lightbulb);
            tx += bulbW + padX / 2;
        } else if (hasColour) {
            dl->AddCircleFilled(ImVec2(tx + dot, std::round(y + h / 2)), dot, u32(ImVec4(rgb[0], rgb[1], rgb[2], 1)));
            tx += 2 * dot + padX / 2;
        }
        ImVec4 text = !on ? p.muted : it.tone == Tone::None ? p.text : ToneColour(it.tone);
        dl->AddText(ImVec2(tx, std::round(y + (h - ImGui::GetTextLineHeight()) / 2)), u32(text), labels[i].c_str());
        if (hovered && b.switches && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("%s%sRight-click for brightness and colour", joined[i] ? it.title.c_str() : "",
                              joined[i] ? "\n" : "");
        else if (hovered && joined[i]) ImGui::SetTooltip("%s", it.title.c_str());

        // The controls, in the body's font, sized to fit the title.
        ImGui::PushFont(fonts_.body);
        ImGui::SetNextWindowSize(ImVec2(std::round(300 * scale_), 0));
        ImGui::SetNextWindowPos(ImVec2(x, y + h + gap), ImGuiCond_Appearing);  // under its button
        if (ImGui::BeginPopup("##controls")) {
            float avail = ImGui::GetContentRegionAvail().x;
            float titleW = std::min(ImGui::CalcTextSize(it.title.c_str()).x, avail * 0.45f);
            switchTile(monitor, key, it, done, avail, titleW);
            ImGui::EndPopup();
        }
        ImGui::PopFont();
        x += w + gap;
        ImGui::PopID();
    }
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(start.x, y + h));
    ImGui::Dummy(ImVec2(0, 0));
}

// switchTile draws an item of a switches block (a light) as a slim row w
// wide, flat on the panel: its title (in a column titleW wide), a thin level line if it has a
// slider (click or drag along it, sent when let go), its colour swatch and
// a switch. A click elsewhere on the tile toggles it.
void App::switchTile(const std::string& monitor, const std::string& key, const Item& it, bool done, float w,
                     float titleW) {
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    double now = ImGui::GetTime();
    auto act = [&](const std::string& type, const std::string& text) {
        client_->Act(monitor, nlohmann::json{{"type", type}, {"id", it.id}, {"text", text}}.dump());
    };
    std::string colour = it.colour.value;
    if (auto c = colourSet_.find(key); c != colourSet_.end() && now - c->second.second < 10) colour = c->second.first;
    float rgb[3];
    bool hasColour = ParseHexColour(colour, rgb);
    int value = it.slider.value;
    if (auto l = levelSet_.find(key); l != levelSet_.end() && now - l->second.second < 10) value = l->second.first;

    float pad = std::round(10 * scale_), lineH = ImGui::GetTextLineHeight();
    float h = std::round(lineH + 12 * scale_);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 end(pos.x + w, pos.y + h);
    float round = std::round(4 * scale_);

    // The tile goes first, letting the line and swatch over it take their
    // own clicks.
    ImGui::SetNextItemAllowOverlap();
    if (ImGui::InvisibleButton("##tile", ImVec2(w, h))) {
        ticked_[key] = {!done, now};
        act("toggle", "");
        done = !done;
    }
    bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (hovered) dl->AddRectFilled(pos, end, u32(p.hover), round);
    bool on = !done;

    // From the right: the switch, the swatch, then the line up to the title.
    float sh = std::round(lineH * 0.75f), sw = std::round(sh * 1.8f);
    float right = pos.x + w - pad - sw - pad;
    float cy = std::round(pos.y + h / 2);

    float sr = std::round(lineH * 0.4f);
    if (it.colour.present) {
        ImVec2 sc(right - sr, cy);
        float hit = sr + std::round(4 * scale_);
        ImGui::SetCursorScreenPos(ImVec2(sc.x - hit, sc.y - hit));
        if (ImGui::InvisibleButton("##colour", ImVec2(2 * hit, 2 * hit))) {
            if (!hasColour) rgb[0] = rgb[1] = rgb[2] = 1;
            std::copy(rgb, rgb + 3, pickColour_);
            ImGui::OpenPopup("##colours");
        }
        bool over = ImGui::IsItemHovered();
        if (over) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Colour");
        }
        float lw = std::max(1.0f, std::round(1.5f * scale_));
        if (hasColour && on) {
            dl->AddCircleFilled(sc, sr, u32(ImVec4(rgb[0], rgb[1], rgb[2], 1)));
            dl->AddCircle(sc, sr, u32(over ? p.text : ImVec4(1, 1, 1, 0.25f)), 0, lw);
        } else {
            dl->AddCircle(sc, sr, u32(over ? p.text : p.muted), 0, lw);
        }
        right -= 2 * sr + pad * 1.5f;
        colourPopup(monitor, key, it);
    }

    float x = pos.x + pad;
    std::string sub = it.tone == Tone::None ? "" : it.subtitle;  // only a warning, e.g. unavailable
    if (!sub.empty()) {
        ImGui::PushFont(fonts_.caption);
        float subW = ImGui::CalcTextSize(sub.c_str()).x;
        dl->AddText(ImVec2(right - subW, std::round(cy - ImGui::GetTextLineHeight() / 2)), u32(ToneColour(it.tone)), sub.c_str());
        ImGui::PopFont();
        right -= subW + pad;
    }

    float tw = it.slider.present ? titleW : right - x;
    dl->AddText(ImVec2(x, std::round(cy - lineH / 2)), u32(on ? p.text : p.muted), fit(it.title, tw).c_str());

    if (it.slider.present && right - (x + tw + pad) > 30 * scale_) {
        // The whole row's height, and a little past each end, takes clicks.
        float slack = std::round(6 * scale_);
        float x0 = x + tw + pad, x1 = right;
        ImGui::SetCursorScreenPos(ImVec2(x0 - slack, pos.y));
        ImGui::InvisibleButton("##level", ImVec2(x1 - x0 + 2 * slack, h));
        if (ImGui::IsItemActive()) {
            float t = (ImGui::GetIO().MousePos.x - x0) / std::max(1.0f, x1 - x0);
            value = std::clamp(int(std::lround(t * 100)), 0, 100);
            levelSet_[key] = {value, now};
            on = true;
        }
        if (ImGui::IsItemDeactivated() && value != it.slider.value) {
            act(it.slider.action, std::to_string(value));
            ticked_[key] = {value == 0, now};
            levelSet_[key] = {value, now};
        }
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("%s %d%%", it.slider.hint.empty() ? "Level" : it.slider.hint.c_str(), on ? value : 0);
        }
        int shown = on ? value : 0;
        ImVec4 fill = hasColour ? ImVec4(rgb[0], rgb[1], rgb[2], 1) : p.accent;
        if (shown == 0) fill = p.muted;
        float th = std::max(2.0f, std::round(3 * scale_));
        float kx = x0 + (x1 - x0) * shown / 100.0f;
        dl->AddRectFilled(ImVec2(x0, cy - th / 2), ImVec2(x1, cy + th / 2), u32(p.frame), th / 2);
        if (shown > 0) dl->AddRectFilled(ImVec2(x0, cy - th / 2), ImVec2(kx, cy + th / 2), u32(fill), th / 2);
    }

    // The switch shows the state; the tile takes its clicks.
    ImVec2 s0(pos.x + w - pad - sw, std::round(cy - sh / 2));
    dl->AddRectFilled(s0, ImVec2(s0.x + sw, s0.y + sh), u32(!done ? p.accent : p.frame), sh / 2);
    float kr = sh / 2 - std::max(2.0f, std::round(2 * scale_));
    float kx = !done ? s0.x + sw - sh / 2 : s0.x + sh / 2;
    dl->AddCircleFilled(ImVec2(kx, s0.y + sh / 2), kr, u32(!done ? ImVec4(1, 1, 1, 1) : p.muted));

    ImGui::SetCursorScreenPos(ImVec2(pos.x, end.y));
    ImGui::Dummy(ImVec2(0, 0));
}

// itemControls draws a checklist item's slider and colour swatch in w x h
// at pos: the slider takes the width the swatch leaves. Letting go of the
// slider, or picking a colour, sends the item's action.
void App::itemControls(const std::string& monitor, const std::string& key, const Item& it, bool done, ImVec2 pos,
                       float w, float h) {
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    double now = ImGui::GetTime();
    auto act = [&](const std::string& type, const std::string& text) {
        client_->Act(monitor, nlohmann::json{{"type", type}, {"id", it.id}, {"text", text}}.dump());
    };

    // The colour now: one just picked, else the server's.
    std::string colour = it.colour.value;
    if (auto c = colourSet_.find(key); c != colourSet_.end() && now - c->second.second < 10) colour = c->second.first;
    float rgb[3];
    bool hasColour = ParseHexColour(colour, rgb);

    float sw = it.colour.present ? std::round(h * 0.7f) : 0;  // the swatch
    float gap = std::round(8 * scale_);
    if (it.slider.present) {
        float sliderW = w - (sw > 0 ? sw + gap : 0);
        int value = it.slider.value;
        if (auto l = levelSet_.find(key); l != levelSet_.end() && now - l->second.second < 10) value = l->second.first;
        if (sliderW > 20 * scale_) {
            ImGui::SetCursorScreenPos(pos);
            ImGui::InvisibleButton("##level", ImVec2(sliderW, h));
            float knob = std::round(5 * scale_);
            float x0 = pos.x + knob, x1 = pos.x + sliderW - knob;
            if (ImGui::IsItemActive()) {
                float t = (ImGui::GetIO().MousePos.x - x0) / std::max(1.0f, x1 - x0);
                value = std::clamp(int(std::lround(t * 100)), 0, 100);
                levelSet_[key] = {value, now};
            }
            if (ImGui::IsItemDeactivated() && value != it.slider.value) {
                act(it.slider.action, std::to_string(value));
                ticked_[key] = {value == 0, now};
                levelSet_[key] = {value, now};
            }
            if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetTooltip("%s %d%%", it.slider.hint.empty() ? "Level" : it.slider.hint.c_str(), value);
            }
            // A thin track, filled in the light's colour up to the knob.
            ImVec4 fill = hasColour ? ImVec4(rgb[0], rgb[1], rgb[2], 1) : p.accent;
            if (value == 0 || done) fill = p.muted;
            float y = std::round(pos.y + h / 2), th = std::max(2.0f, std::round(3 * scale_));
            float kx = x0 + (x1 - x0) * value / 100.0f;
            dl->AddRectFilled(ImVec2(x0, y - th / 2), ImVec2(x1, y + th / 2), u32(p.frame), th / 2);
            dl->AddRectFilled(ImVec2(x0, y - th / 2), ImVec2(kx, y + th / 2), u32(fill), th / 2);
            dl->AddCircleFilled(ImVec2(kx, y), knob, u32(fill));
            dl->AddCircle(ImVec2(kx, y), knob, u32(p.card), 0, std::max(1.0f, scale_));
        }
    }

    if (!it.colour.present) return;
    ImVec2 sp(pos.x + w - sw, std::round(pos.y + (h - sw) / 2));
    ImGui::SetCursorScreenPos(sp);
    if (ImGui::InvisibleButton("##colour", ImVec2(sw, sw))) {
        if (!hasColour) rgb[0] = rgb[1] = rgb[2] = 1;
        std::copy(rgb, rgb + 3, pickColour_);
        ImGui::OpenPopup("##colours");
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetTooltip("Colour");
    }
    float round = std::round(3 * scale_);
    if (hasColour && !done)
        dl->AddRectFilled(sp, ImVec2(sp.x + sw, sp.y + sw), u32(ImVec4(rgb[0], rgb[1], rgb[2], 1)), round);
    dl->AddRect(sp, ImVec2(sp.x + sw, sp.y + sw), u32(ImGui::IsItemHovered() ? p.text : p.muted), round, 0,
                std::max(1.0f, scale_));

    colourPopup(monitor, key, it);
}

// colourPopup is the colour swatches' popup (opened as "##colours"): presets
// and, if the item takes any colour, a hue wheel. A colour picked is sent
// as the item's colour action and shows at once.
void App::colourPopup(const std::string& monitor, const std::string& key, const Item& it) {
    double now = ImGui::GetTime();
    float gap = std::round(8 * scale_);
    auto act = [&](const std::string& type, const std::string& text) {
        client_->Act(monitor, nlohmann::json{{"type", type}, {"id", it.id}, {"text", text}}.dump());
    };
    if (ImGui::BeginPopup("##colours")) {
        auto pick = [&](const std::string& value, const std::string& show) {
            act(it.colour.action, value);
            colourSet_[key] = {show, now};
            ticked_[key] = {false, now};  // picking a colour turns a light on
        };
        // Presets in rows of six, the whites (sent as kelvin, not
        // "#rrggbb") on rows of their own above the hues.
        float ps = std::round(26 * scale_);
        int n = 0, col = 0;
        bool lastWhite = false;
        for (const Swatch& s : it.colour.presets) {
            float c[3];
            if (!ParseHexColour(s.show, c)) continue;
            bool white = s.value.empty() || s.value[0] != '#';
            if (n > 0 && white != lastWhite) col = 0;
            if (col++ % 6 != 0) ImGui::SameLine();
            lastWhite = white;
            ImGui::PushID(n++);
            if (ImGui::ColorButton(s.label.c_str(), ImVec4(c[0], c[1], c[2], 1),
                                   ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(ps, ps))) {
                pick(s.value, s.show);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.label.c_str());
            ImGui::PopID();
        }
        if (it.colour.wheel) {
            if (n > 0) ImGui::Dummy(ImVec2(0, gap / 2));
            ImGui::SetNextItemWidth(6 * ps + 5 * ImGui::GetStyle().ItemSpacing.x);
            ImGui::ColorPicker3("##wheel", pickColour_,
                                ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_NoInputs |
                                    ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoLabel |
                                    ImGuiColorEditFlags_NoAlpha);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                // Only hue and saturation count: brightness is the slider's.
                float hh, ss, vv;
                ImGui::ColorConvertRGBtoHSV(pickColour_[0], pickColour_[1], pickColour_[2], hh, ss, vv);
                ImGui::ColorConvertHSVtoRGB(hh, ss, 1, pickColour_[0], pickColour_[1], pickColour_[2]);
                std::string hex = HexColour(pickColour_);
                pick(hex, hex);
            }
        }
        ImGui::EndPopup();
    }
}

void App::stats(const Block& b) {
    if (!b.title.empty()) {
        ImGui::PushFont(fonts_.caption);
        ImGui::TextColored(Colours().blockTitle, "%s", b.title.c_str());
        ImGui::PopFont();
    }
    size_t n = b.stats.size();
    if (n == 0) return;
    float avail = ImGui::GetContentRegionAvail().x;
    float spacing = 12 * scale_;
    size_t perRow = std::clamp<size_t>(size_t((avail + spacing) / (96 * scale_ + spacing)), 1, n);
    float tileW = (avail - spacing * (perRow - 1)) / perRow;
    for (size_t i = 0; i < n; i++) {
        const Stat& s = b.stats[i];
        if (i % perRow != 0) ImGui::SameLine(0, spacing);
        ImGui::BeginGroup();
        if (s.bar && s.hasLevel) {
            // A bar across the tile, filled to its level (e.g. how much of
            // a limit is used), with the value small beside the label.
            const Palette& p = Colours();
            ImGui::PushFont(fonts_.caption);
            ImVec2 at = ImGui::GetCursorScreenPos();
            mutedText(s.label);
            float vw = ImGui::CalcTextSize(s.value.c_str()).x;
            ImGui::SetCursorScreenPos(ImVec2(at.x + tileW - vw, at.y));
            ImGui::TextColored(ToneColour(s.tone), "%s", s.value.c_str());
            ImGui::PopFont();
            float barH = std::max(6.0f, std::round(8 * scale_)), above = 4 * scale_;
            ImVec2 bar(at.x, ImGui::GetCursorScreenPos().y + above);
            ImVec4 fill = s.tone == Tone::Warn || s.tone == Tone::Bad ? ToneColour(s.tone)
                          : s.tone == Tone::Muted                     ? p.muted
                                                                      : p.accent;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            float r = barH / 2;
            dl->AddRectFilled(bar, ImVec2(bar.x + tileW, bar.y + barH), u32(p.frame), r);
            float fw = std::round(tileW * s.level);
            if (fw > 0) dl->AddRectFilled(bar, ImVec2(bar.x + std::max(fw, barH), bar.y + barH), u32(fill), r);
            ImGui::SetCursorScreenPos(ImVec2(at.x, bar.y));
            ImGui::Dummy(ImVec2(tileW, barH + above));
            ImGui::PushFont(fonts_.caption);
            mutedText(s.detail.empty() ? " " : s.detail);
            ImGui::PopFont();
            ImGui::EndGroup();
            continue;
        }
        ImGui::PushFont(fonts_.caption);
        mutedText(s.label);
        ImGui::PopFont();
        ImGui::PushFont(fonts_.big);
        ImGui::TextColored(ToneColour(s.tone), "%s", s.value.c_str());
        ImGui::PopFont();
        if (IsWeatherIcon(s.icon)) {
            ImVec2 vmin = ImGui::GetItemRectMin(), vmax = ImGui::GetItemRectMax();
            float size = std::round((vmax.y - vmin.y) * 0.95f);
            weatherIcon(s.icon, ImVec2(vmax.x + 8 * scale_, vmax.y - size), size);
        }
        // A flat series, e.g. no rain at all, says nothing worth a chart,
        // unless its scale is fixed: memory steady at 50% still shows.
        bool flat = s.series.empty() ||
                    *std::max_element(s.series.begin(), s.series.end()) == *std::min_element(s.series.begin(), s.series.end());
        if (!flat || (s.top > 0 && !s.series.empty())) {
            sparkline(s.series, ImVec2(tileW, 22 * scale_), s.tone == Tone::None ? Colours().accent : ToneColour(s.tone),
                      s.top);
        }
        ImGui::PushFont(fonts_.caption);
        mutedText(s.detail.empty() ? " " : s.detail);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(tileW, 0));
        ImGui::EndGroup();
    }
    ImGui::Dummy(ImVec2(0, 4 * scale_));
}

void App::table(const std::string& monitor, const Block& b) {
    size_t cols = b.columns.size();
    if (cols == 0) return;
    // The column marked fill takes the spare width, or failing that the
    // left-aligned column with the most text. The rest fit their contents.
    // A short table takes its column widths from the full ones, and its own.
    std::vector<const std::vector<Cell>*> sized;
    for (const Block* full : measure_)
        for (const auto& r : full->rows) sized.push_back(&r);
    for (const auto& r : b.rows) sized.push_back(&r);
    auto fill = std::find_if(b.columns.begin(), b.columns.end(), [](const Column& c) { return c.fill; });
    int stretch = fill != b.columns.end() ? int(fill - b.columns.begin()) : -1;
    size_t most = 0;
    for (size_t c = 0; c < cols && fill == b.columns.end(); c++) {
        if (b.columns[c].align != Align::Left) continue;
        size_t total = 0;
        for (const auto* r : sized)
            if (c < r->size()) total += (*r)[c].text.size();
        if (stretch < 0 || total > most) stretch = int(c), most = total;
    }

    ImGuiTableFlags flags = ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_NoPadOuterX;
    if (!ImGui::BeginTable("##table", int(cols), flags)) return;
    // The rest are as wide as their widest text, measured here: ImGui's own
    // fitting can settle narrower than the text, cutting it off.
    for (size_t c = 0; c < cols; c++) {
        if (int(c) == stretch) {
            ImGui::TableSetupColumn(b.columns[c].title.c_str(), ImGuiTableColumnFlags_WidthStretch);
            continue;
        }
        ImGui::PushFont(fonts_.caption);
        float w = ImGui::CalcTextSize(b.columns[c].title.c_str()).x;
        // A detail line under the text, too: this column doesn't wrap.
        for (const auto* r : sized)
            if (c < r->size() && !(*r)[c].detail.empty())
                w = std::max(w, ImGui::CalcTextSize((*r)[c].detail.c_str()).x);
        ImGui::PopFont();
        for (const auto* rp : sized) {
            const auto& r = *rp;
            if (c >= r.size()) continue;
            w = std::max(w, ImGui::CalcTextSize(r[c].text.c_str()).x);
            if (!r[c].localApp.empty() && grabber_->Has(r[c].localApp))
                w = std::max(w, ImGui::CalcTextSize(icon::Download).x + 8 * scale_);
            if (!r[c].actionType.empty()) w = std::max(w, ImGui::CalcTextSize(icon::Dismiss).x + 8 * scale_);
            if (r[c].HasInput()) {
                // Room for the hint or the value, whichever is longer.
                float t = std::max(ImGui::CalcTextSize(r[c].input.hint.c_str()).x, ImGui::CalcTextSize(r[c].input.value.c_str()).x);
                w = std::max(w, t + ImGui::GetStyle().FramePadding.x * 2 + 8 * scale_);
            }
            if (r[c].HasChoice()) {
                // Room for the longest option and the combo's arrow.
                float widest = 0;
                for (const auto& o : r[c].choice.options) widest = std::max(widest, ImGui::CalcTextSize(o.label.c_str()).x);
                w = std::max(w, widest + ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x * 2);
            }
        }
        ImGui::TableSetupColumn(b.columns[c].title.c_str(), ImGuiTableColumnFlags_WidthFixed, std::ceil(w));
    }

    // A slim line leaves headings out; an open panel always has them.
    bool headers = !slimBlock_ &&
                   std::any_of(b.columns.begin(), b.columns.end(), [](const Column& c) { return !c.title.empty(); });
    if (headers) {
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        ImGui::PushFont(fonts_.caption);
        for (size_t c = 0; c < cols; c++) {
            ImGui::TableSetColumnIndex(int(c));
            textAligned(b.columns[c].title, b.columns[c].align, Colours().muted);
        }
        ImGui::PopFont();
    }
    for (const auto& row : b.rows) {
        ImGui::TableNextRow();
        // As of the last frame; the window keeps drawing a few after input.
        bool rowHovered = ImGui::TableGetHoveredRow() == ImGui::TableGetRowIndex();
        for (size_t c = 0; c < cols && c < row.size(); c++) {
            ImGui::TableSetColumnIndex(int(c));
            const Cell& cell = row[c];
            if (!cell.localApp.empty()) {
                if (grabber_->Has(cell.localApp)) localButton(cell);
                continue;
            }
            if (!cell.actionType.empty()) {
                actionButton(monitor, cell, rowHovered);
                continue;
            }
            if (cell.HasChoice()) {
                choiceCell(monitor, cell);
                continue;
            }
            if (cell.HasInput()) {
                inputCell(monitor, cell);
                continue;
            }
            // The column taking the spare width cuts long text with an
            // ellipsis rather than mid-letter; hovering shows it all.
            std::string shown = int(c) == stretch ? fit(cell.text, ImGui::GetContentRegionAvail().x) : cell.text;
            textAligned(shown, b.columns[c].align, ToneColour(cell.tone));
            if (shown != cell.text && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", cell.text.c_str());
            linkBehaviour(cell.url, cell.open);
            if (!cell.detail.empty() && !slimBlock_) {  // a slim line has no room for it
                ImGui::PushFont(fonts_.caption);
                if (b.columns[c].align == Align::Left) wrapped(cell.detail, Colours().muted);
                else textAligned(cell.detail, b.columns[c].align, Colours().muted);
                ImGui::PopFont();
            }
        }
    }
    ImGui::EndTable();
}

void App::list(const Block& b) {
    const Palette& p = Colours();
    float thumbW = 112 * scale_, thumbH = 84 * scale_;
    float pad = 6 * scale_;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < b.items.size(); i++) {
        const Item& it = b.items[i];
        ImGui::PushID(int(i));
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);

        ImVec2 start = ImGui::GetCursorScreenPos();
        float right = start.x + ImGui::GetContentRegionAvail().x;
        ImGui::SetCursorScreenPos(ImVec2(start.x + pad, start.y + pad));
        ImGui::BeginGroup();
        if (!it.image.empty()) {
            ImVec2 tp = ImGui::GetCursorScreenPos();
            ImVec2 tq(tp.x + thumbW, tp.y + thumbH);
            if (const Texture* t = images_->Get(it.image)) {
                // Crop to the thumbnail's shape rather than squash.
                float ta = float(t->width) / float(t->height), ba = thumbW / thumbH;
                ImVec2 uv0(0, 0), uv1(1, 1);
                if (ta > ba) uv0.x = (1 - ba / ta) / 2, uv1.x = 1 - uv0.x;
                else uv0.y = (1 - ta / ba) / 2, uv1.y = 1 - uv0.y;
                dl->AddImage((ImTextureID)(intptr_t)t->srv, tp, tq, uv0, uv1);
            } else {
                dl->AddRectFilled(tp, tq, u32(p.frame));
            }
            ImGui::Dummy(ImVec2(thumbW, thumbH));
            ImGui::SameLine(0, 12 * scale_);
        }
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(right - pad - ImGui::GetWindowPos().x);
        ImGui::PushFont(fonts_.heading);
        ImGui::TextUnformatted(it.title.c_str());
        ImGui::PopFont();
        if (!it.subtitle.empty()) wrapped(it.subtitle, it.tone == Tone::None ? p.text : ToneColour(it.tone));
        if (!it.detail.empty()) {
            ImGui::PushFont(fonts_.caption);
            wrapped(it.detail, p.muted);
            ImGui::PopFont();
        }
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        ImGui::EndGroup();

        ImVec2 end(right, ImGui::GetItemRectMax().y + pad);
        ImGui::SetCursorScreenPos(start);
        ImGui::InvisibleButton("##item", ImVec2(right - start.x, end.y - start.y));
        dl->ChannelsSetCurrent(0);
        if (ImGui::IsItemHovered() && !it.url.empty()) {
            linkHovered = true;
            dl->AddRectFilled(start, end, u32(p.hover));
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        if (ImGui::IsItemClicked()) OpenURL(it.url, it.open);
        dl->ChannelsMerge();
        ImGui::PopID();
    }
}

// lickButton draws an electric guitar (an Ibanez XPT, all points) in the
// title bar, ending at right, that hides and shows Lick of the Day: in the
// text colour while it's showing, muted while hidden. It returns its left
// edge.
// dimButton is the moon in the title bar, ending at right: it dims the
// window until clicked again, whatever the mouse does. It returns where it
// starts.
float App::dimButton(float right, float mid) {
    const Palette& p = Colours();
    const ImGuiStyle& st = ImGui::GetStyle();
    float w = ImGui::CalcTextSize(icon::Moon).x + st.FramePadding.x * 2;
    ImVec2 origin = ImGui::GetWindowPos();
    ImGui::SetCursorPos(ImVec2(right - w - origin.x, mid - ImGui::GetFrameHeight() / 2));
    ImVec2 at = ImGui::GetCursorScreenPos();
    bool lit = config_.forceDim || ImGui::IsMouseHoveringRect(at, ImVec2(at.x + w, at.y + ImGui::GetFrameHeight()));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, lit ? p.text : p.muted);
    bool clicked = ImGui::Button(icon::Moon);
    ImGui::PopStyleColor(2);
    noDrag_.push_back(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", config_.forceDim ? "Dimmed: click to brighten" : "Dim now");
    if (clicked) {
        config_.forceDim = !config_.forceDim;
        SaveConfig(config_);
    }
    return ImGui::GetItemRectMin().x;
}

// displayOffButton is the monitor beside the moon: it puts every display
// into standby (as Windows does after its idle timeout) without powering
// the monitors off. A mouse move or key press wakes them. It returns where
// it starts.
float App::displayOffButton(float right, float mid) {
    const Palette& p = Colours();
    const ImGuiStyle& st = ImGui::GetStyle();
    float h = ImGui::GetFrameHeight();
    float w = ImGui::CalcTextSize(icon::Monitor).x + st.FramePadding.x * 2;
    ImVec2 origin = ImGui::GetWindowPos();
    ImGui::SetCursorPos(ImVec2(right - w - origin.x, mid - h / 2));
    ImVec2 at = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##displaysOff", ImVec2(w, h));
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered)
        dl->AddRectFilled(at, ImVec2(at.x + w, at.y + h),
                          ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
                          st.FrameRounding);
    // A monitor in lines like the moon and eye beside it: the screen (taller
    // than the font's, which looked squat), its neck and foot, on whole
    // pixels so the lines stay sharp.
    ImU32 ink = u32(hovered ? p.text : p.muted);
    float line = std::max(1.0f, std::round(scale_));
    float sw = std::round(h * 0.64f), sh = std::round(h * 0.46f);
    float neck = std::round(h * 0.09f), footW = std::round(h * 0.34f);
    float total = sh + neck + line;
    float x0 = std::round(at.x + (w - sw) / 2), y0 = std::round(at.y + (h - total) / 2);
    dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + sw, y0 + sh), ink, 1.5f * scale_, 0, line);
    float cx = std::round(x0 + sw / 2);
    dl->AddRectFilled(ImVec2(cx - std::floor(line / 2), y0 + sh), ImVec2(cx - std::floor(line / 2) + line, y0 + sh + neck), ink);
    float footY = y0 + sh + neck;
    dl->AddRectFilled(ImVec2(std::round(cx - footW / 2), footY), ImVec2(std::round(cx + footW / 2), footY + line), ink);
    noDrag_.push_back(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
    if (hovered) ImGui::SetTooltip("Turn the displays off");
    if (clicked) DisplaysOff();
    return ImGui::GetItemRectMin().x;
}

float App::lickButton(float right, float mid) {
    const Palette& p = Colours();
    float size = ImGui::GetFrameHeight();
    ImVec2 origin = ImGui::GetWindowPos();
    ImGui::SetCursorPos(ImVec2(right - origin.x - size, mid - size / 2));
    ImVec2 min = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##lick", ImVec2(size, size));
    bool hovered = ImGui::IsItemHovered();
    bool shown = lick_.Shown();
    if (clicked) lick_.Toggle(), lickClicked_ = ImGui::GetTime();
    noDrag_.push_back(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Flat until hovered, like the buttons beside it.
    if (hovered)
        dl->AddRectFilled(min, ImVec2(min.x + size, min.y + size),
                          ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
                          ImGui::GetStyle().FrameRounding);
    // Solid, so it looks brighter than the line icons beside it: muted
    // while showing, fainter still while hidden, the text colour hovered.
    ImU32 body = u32(hovered ? p.text : shown ? p.muted : mix(p.muted, p.bg, 0.45f));

    // Drawn upright, from -1 (the headstock's tip) to 1 (the body's), leant
    // over to the right, then centred in the button by its bounds: the body
    // is heavier than the headstock.
    float r = size * 0.44f, ca = std::cos(0.75f), sa = std::sin(0.75f);
    std::vector<std::vector<ImVec2>> shapes = {
        // The body: two long horns forward, the treble one longer, and two
        // points behind with a notch between.
        {{0.07f, 0.08f}, {0.32f, -0.30f}, {0.24f, 0.12f}, {0.36f, 0.62f}, {0.30f, 0.98f}, {0.04f, 0.72f},
         {-0.30f, 1.0f}, {-0.32f, 0.56f}, {-0.19f, 0.2f}, {-0.27f, -0.14f}, {-0.07f, 0.08f}},
        {{-0.05f, 0.2f}, {0.05f, 0.2f}, {0.05f, -0.76f}, {-0.05f, -0.76f}},  // neck
        // A pointed headstock, swept back to one side.
        {{-0.06f, -0.74f}, {0.08f, -0.74f}, {0.13f, -0.84f}, {-0.1f, -1.04f}, {-0.09f, -0.86f}},
    };
    ImVec2 lo(FLT_MAX, FLT_MAX), hi(-FLT_MAX, -FLT_MAX);
    for (auto& shape : shapes)
        for (ImVec2& q : shape) {
            q = ImVec2((q.x * ca - q.y * sa) * r, (q.x * sa + q.y * ca) * r);
            lo = ImVec2(std::min(lo.x, q.x), std::min(lo.y, q.y));
            hi = ImVec2(std::max(hi.x, q.x), std::max(hi.y, q.y));
        }
    ImVec2 c(min.x + size / 2 - (lo.x + hi.x) / 2, min.y + size / 2 - (lo.y + hi.y) / 2);
    for (auto& shape : shapes) {
        for (ImVec2& q : shape) q = ImVec2(c.x + q.x, c.y + q.y);
        dl->AddConcavePolyFilled(shape.data(), int(shape.size()), body);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip(shown ? "Hide Lick of the Day" : "Show Lick of the Day");
    return min.x;
}

// mangoButton hides or shows Mango, the Spotify player (starting it if it
// isn't running). Drawn as the low-poly mango of Mango's icon: a mesh
// traced from the user's picture, its colours blended across each facet.
// Grey like its neighbours (fainter while hidden); in colour when hovered.
float App::mangoButton(float right, float mid) {
    float size = ImGui::GetFrameHeight();
    ImVec2 origin = ImGui::GetWindowPos();
    ImGui::SetCursorPos(ImVec2(right - origin.x - size, mid - size / 2));
    ImVec2 min = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##mango", ImVec2(size, size));
    bool hovered = ImGui::IsItemHovered();
    bool shown = mango_.Shown();
    if (clicked) mango_.Toggle(), mangoClicked_ = ImGui::GetTime(), mangoRaised_ = false;
    noDrag_.push_back(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered)
        dl->AddRectFilled(min, ImVec2(min.x + size, min.y + size),
                          ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
                          ImGui::GetStyle().FrameRounding);

    // Rows from the stem down, each from the left edge across to the right;
    // x and y about -1..1, colour 0xRRGGBB.
    struct V {
        float x, y;
        unsigned rgb;
    };
    static const V kMesh[10][6] = {
        {{0.273f, -0.982f, 0x76AF0C}, {0.259f, -0.985f, 0x77B309}, {0.246f, -0.988f, 0x74B108}, {0.232f, -0.991f, 0x72AF09}, {0.220f, -0.993f, 0x73AE0A}, {0.212f, -0.995f, 0x71AB0D}},
        {{0.410f, -0.838f, 0x8D910A}, {0.328f, -0.855f, 0x8AA008}, {0.247f, -0.871f, 0x8EB80B}, {0.165f, -0.888f, 0x88BA0B}, {0.092f, -0.902f, 0x81AC09}, {0.047f, -0.911f, 0x86A918}},
        {{0.507f, -0.610f, 0xAF760F}, {0.374f, -0.637f, 0xA78008}, {0.241f, -0.664f, 0xA6A90A}, {0.108f, -0.691f, 0xA2B70A}, {-0.010f, -0.715f, 0x9AB20D}, {-0.084f, -0.730f, 0x96B01F}},
        {{0.580f, -0.304f, 0xD13818}, {0.382f, -0.344f, 0xE04C07}, {0.184f, -0.384f, 0xED9207}, {-0.014f, -0.424f, 0xF3AB07}, {-0.190f, -0.460f, 0xE5AA08}, {-0.301f, -0.482f, 0xC6AB17}},
        {{0.593f, 0.011f, 0xA81E16}, {0.350f, -0.038f, 0xCF240B}, {0.107f, -0.087f, 0xFD620B}, {-0.136f, -0.137f, 0xFE7E0C}, {-0.352f, -0.180f, 0xFE940D}, {-0.487f, -0.208f, 0xECA31B}},
        {{0.541f, 0.313f, 0x981714}, {0.287f, 0.261f, 0xA91A0E}, {0.034f, 0.210f, 0xEE3310}, {-0.220f, 0.159f, 0xFD560F}, {-0.445f, 0.113f, 0xF67610}, {-0.586f, 0.085f, 0xF98D27}},
        {{0.389f, 0.574f, 0x941513}, {0.166f, 0.529f, 0x9B1611}, {-0.056f, 0.483f, 0xCF2311}, {-0.278f, 0.438f, 0xDF3412}, {-0.476f, 0.398f, 0xEC620F}, {-0.600f, 0.373f, 0xF28423}},
        {{0.219f, 0.789f, 0x8C0F10}, {0.046f, 0.754f, 0x94100E}, {-0.128f, 0.719f, 0xC02415}, {-0.302f, 0.683f, 0xBB1E11}, {-0.457f, 0.652f, 0xC62B0F}, {-0.553f, 0.633f, 0xD24A15}},
        {{-0.020f, 0.928f, 0x78090D}, {-0.124f, 0.907f, 0x850F0F}, {-0.228f, 0.886f, 0xA41611}, {-0.332f, 0.865f, 0xA6160F}, {-0.424f, 0.846f, 0xAD1D10}, {-0.482f, 0.834f, 0xB32914}},
        {{-0.151f, 0.997f, 0x74060B}, {-0.198f, 0.988f, 0x7A080C}, {-0.244f, 0.978f, 0x920F10}, {-0.291f, 0.969f, 0x940F0F}, {-0.332f, 0.961f, 0x96100E}, {-0.358f, 0.955f, 0x960F10}},
    };
    // Grey like the icons beside it (fainter while Mango is hidden), its
    // facets kept as a little light and shade; in colour only when hovered.
    const Palette& p = Colours();
    const ImVec4 grey = shown ? p.muted : mix(p.muted, p.bg, 0.45f);
    const float r = size * 0.42f;
    const ImVec2 c(min.x + size / 2, min.y + size / 2);
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    auto vtx = [&](const V& v) {
        int R = (v.rgb >> 16) & 0xFF, G = (v.rgb >> 8) & 0xFF, B = v.rgb & 0xFF;
        ImU32 colour;
        if (hovered) {
            colour = IM_COL32(R, G, B, 255);
        } else {
            float lum = (0.3f * R + 0.59f * G + 0.11f * B) / 255.0f;  // about 0.3-0.6 on this mango
            float shade = std::clamp(0.75f + (lum - 0.45f) * 1.2f, 0.55f, 1.15f);
            colour = ImGui::ColorConvertFloat4ToU32(
                ImVec4(std::min(1.0f, grey.x * shade), std::min(1.0f, grey.y * shade), std::min(1.0f, grey.z * shade), grey.w));
        }
        dl->PrimWriteVtx(ImVec2(c.x + v.x * r, c.y + v.y * r), uv, colour);
    };
    dl->PrimReserve(9 * 5 * 6, 9 * 5 * 6);
    for (int i = 0; i < 9; i++)
        for (int j = 0; j < 5; j++) {
            const V& a = kMesh[i][j];
            const V& b = kMesh[i][j + 1];
            const V& d = kMesh[i + 1][j];
            const V& e = kMesh[i + 1][j + 1];
            for (const V* q : {&a, &b, &e, &a, &e, &d}) {
                dl->PrimWriteIdx(ImDrawIdx(dl->_VtxCurrentIdx));
                vtx(*q);
            }
        }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip(shown ? "Hide Mango" : "Show Mango");
    return min.x;
}

// shownApps is the apps menu's apps: those installed, less the private ones
// while they're hidden.
std::vector<LaunchApp> App::shownApps() {
    std::vector<LaunchApp> out;
    for (const auto& a : launcher_.Installed()) {
        bool hidden = config_.hideApps && std::find(config_.privateApps.begin(), config_.privateApps.end(), a.name) !=
                                              config_.privateApps.end();
        if (!hidden) out.push_back(a);
    }
    return out;
}

// appsButton draws Windows 95's flag in the title bar, ending at right, that opens a
// menu of apps: the pinned ones (config.json's "pins") at the top, then the
// user's own ("apps"), those in no group A-Z under "Apps" and the rest under
// their groups' headings ("appGroups"). Each has its icon, and a dot while
// it's running; picking one brings it to the front or starts it. It
// returns its left edge.
float App::appsButton(float right, float mid) {
    const Palette& p = Colours();
    float size = ImGui::GetFrameHeight();
    ImVec2 origin = ImGui::GetWindowPos();
    float w = std::round(size * 1.35f);  // wide enough for the flag's trail
    ImGui::SetCursorPos(ImVec2(right - origin.x - w, mid - size / 2));
    bool open = ImGui::IsPopupOpen("##apps");
    if (ImGui::InvisibleButton("##appsButton", ImVec2(w, size))) ImGui::OpenPopup("##apps");
    ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    noDrag_.push_back(ImRect(min, max));
    ImDrawList* bar = ImGui::GetWindowDrawList();
    bool lit = open || ImGui::IsItemHovered();
    // Flat until hovered or open, like the buttons beside it.
    if (lit)
        bar->AddRectFilled(min, max, ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
                           ImGui::GetStyle().FrameRounding);
    // Windows 95's waving flag, greyed out: muted like the guitar, the
    // text colour while hovered or open. The frame is the ink and the panes
    // a darker grey, with a trail of squares off to the upper left, smaller
    // and fainter the further they go.
    ImVec4 ink = lit ? p.text : p.muted, pane = mix(ink, p.bg, 0.42f);
    constexpr float kFlag = 0.54f;  // where the flag starts along the band
    // band maps it, t from the trail's end (0) to the flag's right
    // edge (1) and v from top (0) to bottom (1), into the button: rising
    // to the left, the flag bowed by a wave and its right edge curling in.
    auto band = [&](float t, float v) {
        float f = std::max(0.0f, (t - kFlag) / (1 - kFlag)), arch = 0.035f * std::sin(3.14159f * f);
        float top = 0.08f + 0.27f * t - 0.06f * t * t - arch, bot = 0.58f + 0.32f * t - arch * 0.6f;
        float x = 0.06f + 0.86f * t - v * (0.03f + 0.07f * t * t * t) - 0.07f * v * v * f;
        return ImVec2(min.x + x * w, min.y + (top + v * (bot - top)) * size);
    };
    auto quad = [&](float t0, float t1, float v0, float v1, int n, ImU32 col) {
        std::vector<ImVec2> q;
        for (int k = 0; k <= n; k++) q.push_back(band(t0 + (t1 - t0) * k / n, v0));
        for (int k = 1; k < n; k++) q.push_back(band(t1, v0 + (v1 - v0) * k / n));
        for (int k = 0; k <= n; k++) q.push_back(band(t1 - (t1 - t0) * k / n, v1));
        for (int k = 1; k < n; k++) q.push_back(band(t0, v1 - (v1 - v0) * k / n));
        bar->AddConcavePolyFilled(q.data(), int(q.size()), col);
    };
    quad(kFlag, 1, 0, 1, 6, u32(ink));
    auto fl = [&](float a) { return kFlag + (1 - kFlag) * a; };
    const float g = 0.04f;
    const float panes[4][4] = {{0.1f, 0.5f - g / 2, 0.07f, 0.5f - g}, {0.5f + g / 2, 0.92f, 0.07f, 0.5f - g},
                               {0.1f, 0.5f - g / 2, 0.5f + g, 0.93f}, {0.5f + g / 2, 0.92f, 0.5f + g, 0.93f}};
    for (const auto& q : panes) quad(fl(q[0]), fl(q[1]), q[2], q[3], 6, u32(pane));
    // The trail, column by column from the flag leftwards, rows top to
    // bottom: 1 ink, 2 pane, 0 a gap.
    const char* trail[] = {"121212", "212121", "120211", "201202", "020120", "102010", "010201"};
    float t = kFlag, cw = 0.06f;
    for (int j = 0; j < 7; j++) {
        float t1 = t - cw * 0.35f, t0 = t1 - cw;
        if (t0 < 0) break;
        for (int i = 0; i < 6; i++) {
            if (trail[j][i] == '0') continue;
            ImVec4 c = mix(trail[j][i] == '1' ? ink : pane, p.bg, std::min(0.8f, 0.08f * (j + 1)));
            quad(t0, t1, i / 6.0f + 0.015f, (i + 1) / 6.0f - 0.015f, 2, u32(c));
        }
        t = t0, cw *= 0.86f;
    }
    if (!open && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Apps");

    // Under the button, its right edge lined up with the button's.
    ImGui::SetNextWindowPos(ImVec2(max.x, max.y + 4 * scale_), ImGuiCond_Always, ImVec2(1, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * scale_, 6 * scale_));
    if (ImGui::BeginPopup("##apps")) {
        std::vector<LaunchApp> apps = shownApps();
        const auto& pins = launcher_.Pins();
        float iconSize = std::round(20 * scale_), pad = 6 * scale_;
        float rowH = std::max(iconSize, ImGui::GetTextLineHeight()) + pad * 2;
        float rw = 0;
        for (const auto& a : apps) rw = std::max(rw, ImGui::CalcTextSize(a.name.c_str()).x);
        for (const auto& pin : pins) rw = std::max(rw, ImGui::CalcTextSize(pin.name.c_str()).x);
        rw += iconSize + pad * 4 + 14 * scale_;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float selH = rowH - ImGui::GetStyle().ItemSpacing.y;
        // row draws one line's icon, name and running dot over the
        // Selectable just drawn at at.
        auto row = [&](ImVec2 at, const Texture* icon, const std::string& name, bool running) {
            float cy = at.y + selH / 2;
            ImVec2 ic(at.x + pad, std::round(cy - iconSize / 2));
            if (icon) dl->AddImage((ImTextureID)(intptr_t)icon->srv, ic, ImVec2(ic.x + iconSize, ic.y + iconSize));
            float th = ImGui::GetTextLineHeight();
            dl->AddText(ImVec2(ic.x + iconSize + pad * 1.5f, std::round(cy - th / 2)), u32(p.text), name.c_str());
            if (running) dl->AddCircleFilled(ImVec2(at.x + rw - pad - 3 * scale_, cy), 3 * scale_, u32(p.good));
        };

        // The pinned apps first, as the taskbar had them: a click brings
        // up the window used last, or starts the app; a middle click starts
        // another.
        for (size_t i = 0; i < pins.size(); i++) {
            const PinnedApp& pin = pins[i];
            ImGui::PushID(int(i));
            std::vector<uintptr_t> mine = PinWindows(pin.kind, pin.target, openWindows_);
            ImVec2 at = ImGui::GetCursorScreenPos();
            bool picked = ImGui::Selectable("##pin", false, 0, ImVec2(rw, selH));
            bool middle = ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Middle);
            if (middle || (picked && mine.empty())) {
                launcher_.Start(pin);
            } else if (picked) {
                windows_->Show(PinTarget(mine, 0, windows_->LastActive()));
            }
            if (middle) ImGui::CloseCurrentPopup();
            row(at, launcher_.PinIcon(pin, *images_), pin.name, !mine.empty());
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ImGui::SetTooltip("%s", mine.empty() ? "Start" : "Running: bring to the front\nMiddle-click for a new window");
            ImGui::PopID();
        }

        // Then the user's own apps, under their headings (see
        // MenuSections).
        auto heading = [&](const char* name) {
            ImGui::Dummy(ImVec2(0, 2 * scale_));
            ImGui::PushFont(fonts_.caption);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad);
            ImGui::TextColored(p.muted, "%s", name);
            ImGui::PopFont();
        };
        auto appRow = [&](const LaunchApp& a) {
            ImGui::PushID(a.name.c_str());
            ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##app", false, 0, ImVec2(rw, selH))) launcher_.Open(a);
            bool running = launcher_.Running(a);
            row(at, images_->Get(launcher_.Icon(a, *images_, int(iconSize))), a.name, running);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                ImGui::SetTooltip("%s", running ? "Running: bring to the front" : "Start");
            ImGui::PopID();
        };
        std::vector<std::string> names;
        for (const auto& a : apps) names.push_back(a.name);
        for (const auto& section : MenuSections(names, config_.appGroups, config_.privateApps, !pins.empty())) {
            if (!section.name.empty()) heading(section.name.c_str());
            for (const auto& name : section.apps)
                for (const auto& a : apps)
                    if (a.name == name) appRow(a);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    return min.x;
}

// notePlays notes, every five minutes, the day for each game with a window
// open, however it was started, for the games menu's order. It only needs
// one sighting a day, so a session shorter than that may be missed.
void App::notePlays() {
    double now = ImGui::GetTime();
    if (now - playsChecked_ < 300 || !games_.Count()) return;
    playsChecked_ = now;
    int today = int(std::time(nullptr) / 86400);
    bool changed = false;
    for (const auto& g : games_.List())
        for (const auto& ow : openWindows_)
            if (GameOwns(g, ow.match.exe, ow.match.family)) {
                changed |= AddPlayDay(config_.gamePlays, g.found, today);
                break;
            }
    if (changed) SaveConfig(config_);
}

// gamesButton draws a joystick in the title bar, ending at right, that
// opens a menu of the installed games (see Games), most played first
// (see SortGamesByUse), each with its
// icon and a dot while it's running. Picking one brings its window to the
// front, or starts it through its store; right-clicking one hides it, and
// hidden ones can be put back from "Hidden" at the bottom. It returns its
// left edge.
float App::gamesButton(float right, float mid) {
    const Palette& p = Colours();
    float size = ImGui::GetFrameHeight();
    ImVec2 origin = ImGui::GetWindowPos();
    ImGui::SetCursorPos(ImVec2(right - origin.x - size, mid - size / 2));
    bool open = ImGui::IsPopupOpen("##games");
    if (ImGui::InvisibleButton("##gamesButton", ImVec2(size, size))) {
        games_.Scan();  // catches what's been installed since (at most once a minute)
        ImGui::OpenPopup("##games");
    }
    ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    noDrag_.push_back(ImRect(min, max));
    ImDrawList* bar = ImGui::GetWindowDrawList();
    bool lit = open || ImGui::IsItemHovered();
    if (lit)
        bar->AddRectFilled(min, max, ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
                           ImGui::GetStyle().FrameRounding);
    // An arcade joystick, solid like the guitar beside it (muted, the text
    // colour while hovered or open): a ball on a stick leant left, a domed
    // base and a fire button. Drawn from -1 to 1 and centred in the button
    // by its bounds, so it sits level with its neighbours.
    ImU32 ink = u32(lit ? p.text : p.muted);
    float r = size * 0.5f;
    const float ballX = -0.2f, ballY = -0.5f, ballR = 0.27f;
    const ImVec2 lo(-0.64f, ballY - ballR), hi(0.64f, 0.8f);
    ImVec2 c((min.x + max.x) / 2 - (lo.x + hi.x) / 2 * r, (min.y + max.y) / 2 - (lo.y + hi.y) / 2 * r);
    auto at = [&](float x, float y) { return ImVec2(c.x + x * r, c.y + y * r); };
    bar->AddRectFilled(at(-0.64f, 0.46f), at(0.64f, 0.8f), ink, 0.12f * r);    // base
    bar->AddRectFilled(at(-0.36f, 0.3f), at(0.36f, 0.52f), ink, 0.11f * r);    // dome
    bar->AddLine(at(0, 0.36f), at(ballX, ballY), ink, 0.19f * r);              // stick
    bar->AddCircleFilled(at(ballX, ballY), ballR * r, ink);                    // ball
    bar->AddRectFilled(at(0.36f, 0.3f), at(0.56f, 0.5f), ink, 0.08f * r);      // fire button
    if (!open && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Games");

    ImGui::SetNextWindowPos(ImVec2(max.x, max.y + 4 * scale_), ImGuiCond_Always, ImVec2(1, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * scale_, 6 * scale_));
    if (ImGui::BeginPopup("##games")) {
        std::vector<Game> all = games_.List(), shown, hidden;
        SortGamesByUse(all, config_.gamePlays, int(std::time(nullptr) / 86400));
        for (auto& g : all) {
            bool hide = std::find(config_.hiddenGames.begin(), config_.hiddenGames.end(), g.name) != config_.hiddenGames.end();
            (hide ? hidden : shown).push_back(std::move(g));
        }
        float iconSize = std::round(20 * scale_), pad = 6 * scale_;
        float rowH = std::max(iconSize, ImGui::GetTextLineHeight()) + pad * 2;
        float rw = 0;
        for (const auto& g : shown) rw = std::max(rw, ImGui::CalcTextSize(g.name.c_str()).x);
        rw = std::max(rw, ImGui::CalcTextSize("Hidden").x + 20 * scale_);
        rw += iconSize + pad * 4 + 14 * scale_;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float selH = rowH - ImGui::GetStyle().ItemSpacing.y;
        std::string hide, unhide;
        for (const auto& g : shown) {
            ImGui::PushID((std::string(GameStoreName(g.store)) + g.id + g.dir).c_str());
            uintptr_t win = 0;
            for (const auto& ow : openWindows_)
                if (GameOwns(g, ow.match.exe, ow.match.family)) {
                    win = ow.id;
                    break;
                }
            ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##game", false, 0, ImVec2(rw, selH))) {
                if (win) {
                    windows_->Show(win);
                } else {
                    games_.Start(g);
                }
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !ImGui::IsPopupOpen("##gameMenu"))
                ImGui::SetTooltip("%s\n%s", GameStoreName(g.store), win ? "Running: bring to the front" : "Start");
            if (ImGui::BeginPopupContextItem("##gameMenu")) {
                // Rename: Enter keeps the new name; an empty one (or the
                // name it was found as) goes back to that.
                static char renameBuf[128];
                if (ImGui::IsWindowAppearing()) std::snprintf(renameBuf, sizeof renameBuf, "%s", g.name.c_str());
                ImGui::TextColored(p.muted, "Rename");
                ImGui::SetNextItemWidth(220 * scale_);
                if (ImGui::InputText("##rename", renameBuf, sizeof renameBuf, ImGuiInputTextFlags_EnterReturnsTrue)) {
                    std::string name = renameBuf;
                    if (name.empty() || name == g.found) {
                        config_.gameNames.erase(g.found);
                    } else {
                        config_.gameNames[g.found] = name;
                    }
                    SaveConfig(config_);
                    games_.SetSources(config_.gameFolders, config_.gameShortcuts, config_.gameNames);
                    games_.Scan();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Hide from this menu")) hide = g.name;
                ImGui::EndPopup();
            }
            float cy = at.y + selH / 2;
            ImVec2 ic(at.x + pad, std::round(cy - iconSize / 2));
            if (const Texture* t = games_.Icon(g, *images_))
                dl->AddImage((ImTextureID)(intptr_t)t->srv, ic, ImVec2(ic.x + iconSize, ic.y + iconSize));
            float th = ImGui::GetTextLineHeight();
            dl->AddText(ImVec2(ic.x + iconSize + pad * 1.5f, std::round(cy - th / 2)), u32(p.text), g.name.c_str());
            if (win) dl->AddCircleFilled(ImVec2(at.x + rw - pad - 3 * scale_, cy), 3 * scale_, u32(p.good));
            ImGui::PopID();
        }
        if (!hidden.empty()) {
            if (!shown.empty()) ImGui::Separator();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad);
            if (ImGui::BeginMenu("Hidden")) {
                for (const auto& g : hidden)
                    if (ImGui::MenuItem(g.name.c_str())) unhide = g.name;
                ImGui::EndMenu();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Pick one to put it back");
        }
        if (!hide.empty()) {
            config_.hiddenGames.push_back(hide);
            SaveConfig(config_);
        }
        if (!unhide.empty()) {
            auto& h = config_.hiddenGames;
            h.erase(std::remove(h.begin(), h.end(), unhide), h.end());
            SaveConfig(config_);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    return min.x;
}

namespace {

// BoundsCanvas draws through another canvas and keeps what it covered.
class BoundsCanvas : public Canvas {
public:
    explicit BoundsCanvas(Canvas& c) : c_(c) {}
    ImRect bounds{FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX};
    void Circle(Vec2f c, float r, Rgba col) override { see(c, r, r), c_.Circle(c, r, col); }
    void Ellipse(Vec2f c, float rx, float ry, float rot, Rgba col) override {
        see(c, std::max(rx, ry), std::max(rx, ry)), c_.Ellipse(c, rx, ry, rot, col);
    }
    void Line(Vec2f a, Vec2f b, float w, Rgba col) override { see(a, w / 2, w / 2), see(b, w / 2, w / 2), c_.Line(a, b, w, col); }
    void Polygon(const Vec2f* p, int n, Rgba col) override {
        for (int i = 0; i < n; i++) see(p[i], 0, 0);
        c_.Polygon(p, n, col);
    }

private:
    void see(Vec2f p, float rx, float ry) { bounds.Add(ImRect(p.x - rx, p.y - ry, p.x + rx, p.y + ry)); }
    Canvas& c_;
};

}  // namespace

// cat moves Mag, the black cat, on a frame and draws him along the top of
// the Recent column, when he's there.
void App::cat(float width) {
    float size = 1.6f * scale_;
    // His space is 68 units tall: 64 above the floor (an arched tail),
    // 4 below (rounded paws and his rim).
    float h = std::round(68 * size);
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, h));
    double t = ImGui::GetTime();
    magTop_ = Vec2f{at.x + width / 2, at.y + h - 4 * size};

    CatWorld w;
    w.half = width / 2 / size;
    // The space below the panels, if it's tall enough for him (and the
    // panels are full-width rows, whose edge he can jump up onto).
    if (gapRect_.GetHeight() >= 76 * size) {
        w.gapHalf = gapRect_.GetWidth() / 2 / size;
        magBottom_ = Vec2f{gapRect_.GetCenter().x, gapRect_.Max.y - 6 * size};
        if (compact_) w.ledge = (magBottom_.y - gapRect_.Min.y) / size;
    }
    std::time_t now = std::time(nullptr);
    std::tm l{};
    localtime_s(&l, &now);
    w.clock = float(l.tm_hour * 3600 + l.tm_min * 60 + l.tm_sec);
    w.day = l.tm_year * 400 + l.tm_yday;
    // The weather now, from the forecast's "Now" tile.
    for (const auto& s : model_.Snapshots())
        for (const auto& st : s.summary)
            if (st.label == "Now" && IsWeatherIcon(st.icon)) {
                w.rain = st.icon == "rain" || st.icon == "drizzle" || st.icon == "showers" || st.icon == "storm";
                w.warm = std::atof(st.value.c_str()) >= 20;
            }

    CatInput in;
    ImGuiIO& io = ImGui::GetIO();
    Vec2f floor = magNow_.place == CatPlace::Top ? magTop_ : magBottom_;
    bool free = !settingsOpen_ && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    in.hover = free && ImGui::IsMousePosValid() && magRect_.Contains(io.MousePos);
    in.mouse = Vec2f{(io.MousePos.x - floor.x) / size, (io.MousePos.y - floor.y) / size};
    in.click = in.hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    int64_t newest = model_.LastEventID();
    in.event = magEventSeen_ >= 0 && newest > magEventSeen_;
    magEventSeen_ = newest;

    magNow_ = mag_.Step(t, w, in);
    magRect_ = ImRect();
    if (magNow_.place == CatPlace::Top) {
        ImGui::PushClipRect(at, ImVec2(at.x + width, at.y + h), true);
        drawMag(ImGui::GetWindowDrawList(), magTop_, size);
        ImGui::PopClipRect();
    }
    // Asleep, his breathing and Z's are slow: ten frames a second will do.
    catInterval_ = magNow_.asleep >= 1 && magNow_.purr == 0 ? 100 : 33;
}

// drawMag draws Mag as he is this frame, with a "mrrp" when he's saying
// it, and keeps where he is for the mouse.
void App::drawMag(ImDrawList* dl, Vec2f floor, float size) {
    double t = ImGui::GetTime();
    DrawListCanvas canvas(dl);
    BoundsCanvas bounds(canvas);
    DrawCat(bounds, magNow_, t, floor, size);
    magRect_ = bounds.bounds;
    magRect_.ClipWith(ImRect(dl->GetClipRectMin(), dl->GetClipRectMax()));
    if (magNow_.say > 0.02f) {
        const Palette& p = Colours();
        Vec2f head = CatHead(magNow_, floor, size);
        ImFont* f = fonts_.caption;
        const char* text = "mrrp";
        ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, text);
        float pad = 4 * scale_;
        ImVec2 min(head.x + magNow_.facing * 6 * size - (magNow_.facing < 0 ? ts.x + pad * 2 : 0), head.y - ts.y - pad * 2);
        ImVec2 max(min.x + ts.x + pad * 2, min.y + ts.y + pad * 2);
        float a = magNow_.say;
        ImVec4 bg = p.card, fg = p.text;
        bg.w *= a, fg.w *= a;
        dl->AddRectFilled(min, max, u32(bg), 6 * scale_);
        ImVec4 edge = p.border;
        edge.w *= a;
        dl->AddRect(min, max, u32(edge), 6 * scale_);
        dl->AddText(f, f->FontSize, ImVec2(min.x + pad, min.y + pad), u32(fg), text);
    }
}

// gapBelowCards keeps the empty space at the bottom of the cards' column
// this frame, for Mag to go to; it's called inside that child window.
void App::gapBelowCards() {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    float top = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y;
    ImRect r(win->Rect().Min.x, top, win->Rect().Max.x, win->Rect().Max.y);
    gapRect_ = r.GetHeight() > 0 && r.GetWidth() > 0 ? r : ImRect();
}

// catBottom draws Mag in the space below the panels, in a window of his own
// over them (he can sit on the last one's edge) that takes no input.
void App::catBottom() {
    if (!config_.cat || magNow_.place != CatPlace::Bottom || gapRect_.GetHeight() <= 0 || settingsOpen_) return;
    float size = 1.6f * scale_;
    ImVec2 min(gapRect_.Min.x, gapRect_.Min.y - 60 * size), max = gapRect_.Max;
    ImGui::SetNextWindowPos(min);
    ImGui::SetNextWindowSize(ImVec2(max.x - min.x, max.y - min.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("##mag", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground);
    drawMag(ImGui::GetWindowDrawList(), magBottom_, size);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

float App::landHeight() const { return std::round((compact_ ? 140 : 160) * scale_); }

// skyHeight is how tall sky draws, 0 when it draws nothing.
float App::skyHeight() const {
    if (!ParsePlace(config_.place)) return 0;
    float pad = (compact_ ? 7 : 10) * scale_;
    return landHeight() + std::round(pad * 0.7f) * 2 + fonts_.caption->FontSize;
}

// mediaLineHeight is one line of Now playing's bar (and the brightness bar).
float App::mediaLineHeight() const {
#ifndef _WIN32
    return 0;  // no Now playing on Linux
#endif
    return std::round(fonts_.caption->FontSize + (compact_ ? 8 : 10) * scale_);
}

// mediaBarLines is how many lines Now playing's bar has: one per session
// showing (at most kMediaLines), or one saying nothing is.
static constexpr int kMediaLines = 4;
static int mediaBarLines(const Snapshot& media) {
    return std::clamp(int(media.blocks.size()), 1, kMediaLines);
}

float App::mediaBarHeight() const {
    float line = mediaLineHeight();
    if (line <= 0) return 0;
    int n = mediaBarLines(mediaPanel_);
    return line * n + std::round(4 * scale_) * (n - 1);
}

// mediaBar draws what's playing, a line for each app playing, stacked
// (playing ones first). With nothing playing it says so and stays put.
void App::mediaBar(float width) {
#ifndef _WIN32
    return;  // no Now playing on Linux
#endif
    float h = mediaLineHeight(), gap = std::round(4 * scale_);
    ImVec2 at = ImGui::GetCursorScreenPos();
    int n = mediaBarLines(mediaPanel_);
    for (int i = 0; i < n; i++) {
        ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + i * (h + gap)));
        mediaLine(width, i < int(mediaPanel_.blocks.size()) ? &mediaPanel_.blocks[i] : nullptr);
    }
}

// mediaLine draws one session in one line: the track and artist,
// previous, play/pause and next, and its progress as a thin line along the
// bottom; or, for no session, "Nothing playing".
void App::mediaLine(float width, const Block* b) {
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float s = scale_, h = mediaLineHeight();
    float pad = (compact_ ? 6 : 8) * s;
    ImVec2 start = ImGui::GetCursorScreenPos(), end(start.x + width, start.y + h);
    const Item* it = b && !b->items.empty() ? &b->items[0] : nullptr;
    Media m = b ? b->media : Media{};

    ImGui::PushID("##media");
    ImGui::PushID(m.id.c_str());
    dl->AddRectFilled(start, end, u32(p.card));
    ImGui::PushFont(fonts_.caption);
    float lineH = ImGui::GetTextLineHeight(), ty = std::round(start.y + (h - lineH) / 2);

    // Controls at the right, flat and dim until hovered.
    float btn = h, right = end.x - 2 * s;
    bool overControl = false;
    auto control = [&](const char* glyph, bool enabled, MediaCommand c, const char* tip) {
        right -= btn;
        ImVec2 a(right, start.y), z(right + btn, end.y);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(glyph);
        bool clicked = ImGui::InvisibleButton("##c", ImVec2(btn, h)) && enabled;
        bool hovered = ImGui::IsItemHovered() && enabled;
        ImGui::PopID();
        if (hovered) {
            overControl = true;
            dl->AddRectFilled(a, z, u32(p.hover));
            ImGui::SetTooltip("%s", tip);
        }
        if (clicked) media_->Command(c, m.id);
        ImVec2 gs = ImGui::CalcTextSize(glyph);
        ImVec4 col = !enabled ? mix(p.muted, p.card, 0.5f) : hovered ? p.text : p.muted;
        dl->AddText(ImVec2(std::round(right + (btn - gs.x) / 2), ty), u32(col), glyph);
    };
    control(icon::Next, m.canNext, MediaCommand::Next, "Next");
    control(m.playing ? icon::Pause : icon::Play, m.canToggle, MediaCommand::TogglePlay, m.playing ? "Pause" : "Play");
    control(icon::Previous, m.canPrevious, MediaCommand::Previous, "Previous");

    float x = start.x + pad;
    float textW = right - 4 * s - x;
    if (it) {
        std::string title = fit(it->title, textW);
        dl->AddText(ImVec2(x, ty), u32(m.playing ? p.text : p.muted), title.c_str());
        float tw = ImGui::CalcTextSize(title.c_str()).x;
        if (!it->subtitle.empty() && textW - tw > 30 * s) {
            std::string artist = fit("  " + it->subtitle, textW - tw);
            dl->AddText(ImVec2(x + tw, ty), u32(p.muted), artist.c_str());
        }
    } else {
        dl->AddText(ImVec2(x, ty), u32(mix(p.muted, p.card, 0.3f)), "Nothing playing");
    }

    // Progress, moved on by the time since Windows last said where it was.
    double pos = 0;
    if (m.duration > 0) {
        double now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        pos = std::clamp(m.position + (m.playing ? now - m.asOf : 0), 0.0, m.duration);
        float lh = std::max(1.0f, std::round(2 * s));
        dl->AddRectFilled(ImVec2(start.x, end.y - lh), ImVec2(start.x + width * float(pos / m.duration), end.y),
                          u32(m.playing ? p.accent : p.muted));
    }
    ImGui::PopFont();
    bevel(start, end);

    // Over the rest of the bar, the whole story.
    ImGui::SetCursorScreenPos(start);
    ImGui::Dummy(ImVec2(width, h));
    if (it && !overControl && ImGui::IsItemHovered()) {
        std::string tip = it->title;
        if (!it->subtitle.empty()) tip += "\n" + it->subtitle;
        if (!it->detail.empty()) tip += "\n" + it->detail;
        if (m.duration > 0) tip += "\n" + FormatTime(pos) + " / " + FormatTime(m.duration);
        if (!m.playing) tip += "\nPaused";
        ImGui::SetTooltip("%s", tip.c_str());
    }
    ImGui::PopID();
    ImGui::PopID();
}

// sliderCard draws a level, 0 to 100, as a slider in a slim card like Now
// playing's: a glyph, the track and the percentage. Dragging along it sets
// value as it goes; the wheel nudges it by step. off greys the track (e.g.
// muted). It returns whether value changed, and sets glyphClicked or
// glyphMenu when the glyph was clicked or right-clicked (if it's a button).
bool App::sliderCard(const char* id, float width, float h, const char* glyph, bool glyphButton, int& value, int step,
                     bool off, const std::string& tip, bool* glyphClicked, bool* glyphMenu) {
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float s = scale_;
    float pad = (compact_ ? 6 : 8) * s;
    ImVec2 start = ImGui::GetCursorScreenPos(), end(start.x + width, start.y + h);
    bool changed = false;

    ImGui::PushID(id);
    dl->AddRectFilled(start, end, u32(p.card));
    ImGui::PushFont(fonts_.caption);
    float lineH = ImGui::GetTextLineHeight(), ty = std::round(start.y + (h - lineH) / 2);

    float glyphW = ImGui::CalcTextSize(glyph).x + pad * 2;
    bool glyphHovered = false;
    if (glyphButton) {
        ImGui::SetCursorScreenPos(start);
        if (ImGui::InvisibleButton("##glyph", ImVec2(glyphW, h)) && glyphClicked) *glyphClicked = true;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && glyphMenu) *glyphMenu = true;
        glyphHovered = ImGui::IsItemHovered();
        if (glyphHovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    ImGui::SetCursorScreenPos(ImVec2(start.x + (glyphButton ? glyphW : 0), start.y));
    ImGui::InvisibleButton("##level", ImVec2(width - (glyphButton ? glyphW : 0), h));
    bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    float x = start.x + pad;
    ImVec4 iconCol = hovered || active || glyphHovered ? p.text : p.muted;
    dl->AddText(ImVec2(x, ty), u32(iconCol), glyph);
    x += ImGui::CalcTextSize(glyph).x + pad;
    // The widest the percentage gets, so the track doesn't move.
    float numW = ImGui::CalcTextSize("100%").x;
    float knob = std::round(5 * s);
    float x0 = x + knob, x1 = end.x - pad - numW - pad - knob;
    if (active) {
        float t = (ImGui::GetIO().MousePos.x - x0) / std::max(1.0f, x1 - x0);
        int v = std::clamp(int(std::lround(t * 100)), 0, 100);
        changed = v != value;
        value = v;
    } else if ((hovered || glyphHovered) && ImGui::GetIO().MouseWheel != 0) {
        int d = ImGui::GetIO().MouseWheel > 0 ? step : -step;
        value = std::clamp((value + d) / step * step, 0, 100);
        changed = true;
    }
    if ((hovered || active || glyphHovered) && !tip.empty()) ImGui::SetTooltip("%s", tip.c_str());
    if (hovered || active) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    float y = std::round(start.y + h / 2), th = std::max(2.0f, std::round(3 * s));
    float kx = x0 + (x1 - x0) * value / 100.0f;
    ImVec4 fill = off ? p.muted : hovered || active ? p.accent : mix(p.muted, p.accent, 0.5f);
    dl->AddRectFilled(ImVec2(x0, y - th / 2), ImVec2(x1, y + th / 2), u32(p.frame), th / 2);
    dl->AddRectFilled(ImVec2(x0, y - th / 2), ImVec2(kx, y + th / 2), u32(fill), th / 2);
    dl->AddCircleFilled(ImVec2(kx, y), knob, u32(fill));
    dl->AddCircle(ImVec2(kx, y), knob, u32(p.card), 0, std::max(1.0f, s));
    char num[8];
    std::snprintf(num, sizeof(num), "%d%%", value);
    float nw = ImGui::CalcTextSize(num).x;
    dl->AddText(ImVec2(end.x - pad - nw, ty), u32(p.muted), num);
    ImGui::PopFont();
    bevel(start, end);
    ImGui::PopID();
    return changed;
}

float App::brightnessBarHeight() {
    if (!brightness_->Available()) return 0;
    return mediaLineHeight();
}

// brightnessBar draws the monitor's brightness as a slider; the wheel
// nudges it by 5.
void App::brightnessBar(float width) {
    float h = brightnessBarHeight();
    if (h <= 0) return;
    int value = brightness_->Value();
    char tip[48];
    std::snprintf(tip, sizeof tip, "Monitor brightness %d%%", value);
    if (sliderCard("##brightness", width, h, icon::Brightness, false, value, 5, false, tip, nullptr, nullptr))
        brightness_->Set(value);
}

float App::volumeBarHeight() {
    if (!volume_->Available()) return 0;
    return mediaLineHeight();
}

// volumeBar draws the speakers' volume as a slider over the brightness's,
// as the tray's volume icon would have opened; the wheel nudges it by 2,
// and a click on the speaker mutes it or brings it back. Right-click the
// speaker for the volume mixer (each app's own volume) and Windows' sound
// settings, e.g. to switch speakers.
void App::volumeBar(float width) {
    float h = volumeBarHeight();
    if (h <= 0) return;
    const Palette& p = Colours();
    int value = volume_->Value();
    bool muted = volume_->Muted(), clicked = false, menu = false;
    std::string tip = volume_->Device();
    if (tip.empty()) tip = "Volume";
    tip += muted ? "\nMuted: click the speaker to unmute" : "\nClick the speaker to mute";
    tip += "\nRight-click it for the mixer and sound settings";
    ImVec2 cardTop = ImGui::GetCursorScreenPos();
    if (sliderCard("##volume", width, h, muted ? icon::SpeakerMuted : icon::Speaker, true, value, 2, muted, tip, &clicked, &menu))
        volume_->Set(value);
    if (clicked) volume_->SetMuted(!muted);

    ImGui::PushID("##volumeMenus");
    if (menu) ImGui::OpenPopup("##speaker");
    bool openMixer = false;
    if (ImGui::BeginPopup("##speaker")) {
        if (ImGui::MenuItem("Volume mixer")) openMixer = true;
        ImGui::Separator();
        // The classic panel: where devices are disabled (say, a monitor's
        // speakers a graphics driver made the default) or picked.
        if (ImGui::MenuItem("Sound devices")) Volume::OpenDevices();
        if (ImGui::MenuItem("Sound settings")) Volume::OpenSettings();
        ImGui::EndPopup();
    }
    if (openMixer) ImGui::OpenPopup("##mixer");
    // The mixer, over the card, its bottom left on the card's top left.
    ImGui::SetNextWindowPos(ImVec2(cardTop.x, cardTop.y - 4 * scale_), ImGuiCond_Appearing, ImVec2(0, 1));
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    if (ImGui::BeginPopup("##mixer")) {
        std::vector<AppVolume> apps = volume_->Apps();
        ImGui::PushFont(fonts_.caption);
        ImGui::TextColored(p.muted, "Volume mixer");
        if (apps.empty()) ImGui::TextColored(p.muted, "Nothing's using the speakers.");
        float nameW = 0;
        for (const auto& a : apps) nameW = std::max(nameW, ImGui::CalcTextSize(a.name.c_str()).x);
        nameW = std::min(nameW, width * 0.4f);
        for (const auto& a : apps) {
            ImGui::PushID(a.name.c_str());
            // The speaker mutes it, as on the card.
            const char* g = a.muted ? icon::SpeakerMuted : icon::Speaker;
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, a.muted ? p.muted : p.text);
            if (ImGui::Button(g)) volume_->SetAppMuted(a.name, !a.muted);
            ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(a.muted ? "Unmute" : "Mute");
            ImGui::SameLine();
            ImVec2 at = ImGui::GetCursorPos();
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(a.muted ? p.muted : p.text, "%s", a.name.c_str());
            ImGui::SameLine(at.x + nameW + 8 * scale_);
            ImGui::SetNextItemWidth(-1);
            int v = a.value;
            if (ImGui::SliderInt("##level", &v, 0, 100, "%d%%")) volume_->SetApp(a.name, v);
            ImGui::PopID();
        }
        ImGui::PopFont();
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

float App::netBarHeight() {
    if (!net_.Available()) return 0;
    float h = mediaLineHeight();
    if (config_.netExpanded) h += std::round(64 * scale_);
    return h;
}

// netBar shows the network's speeds, down and up, on a slim line in place
// of the tray's network icon; a click opens it to a graph of the last two
// minutes (down filled in the accent, up as a line), and closes it again.
void App::netBar(float width) {
    float h = netBarHeight();
    if (h <= 0) return;
    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float s = scale_, lineH0 = mediaLineHeight();
    float pad = (compact_ ? 6 : 8) * s;
    ImVec2 start = ImGui::GetCursorScreenPos(), end(start.x + width, start.y + h);
    const NetHistory& hist = net_.History();
    NetRate now = hist.Latest();
    ImVec4 downCol = p.accent, upCol = p.good;

    ImGui::PushID("##net");
    dl->AddRectFilled(start, end, u32(p.card));
    ImGui::PushFont(fonts_.caption);
    float lineH = ImGui::GetTextLineHeight(), ty = std::round(start.y + (lineH0 - lineH) / 2);
    ImGui::SetCursorScreenPos(start);
    if (ImGui::InvisibleButton("##line", ImVec2(width, lineH0))) {
        config_.netExpanded = !config_.netExpanded;
        SaveConfig(config_);
    }
    bool hovered = ImGui::IsItemHovered();
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        std::string tip = net_.Adapters();
        tip += "\nPeak in the last two minutes: " + FormatRate(hist.Peak());
        tip += config_.netExpanded ? "\nClick to hide the graph" : "\nClick for a graph";
        ImGui::SetTooltip("%s", tip.c_str());
    }
    // Down then up, each an arrow in its graph colour and the speed, in
    // columns wide enough that the line doesn't shuffle as they change.
    float x = start.x + pad, col = ImGui::CalcTextSize("99.9 MB/s").x + pad * 2;
    auto speed = [&](const char* arrow, ImVec4 c, double rate) {
        dl->AddText(ImVec2(x, ty), u32(c), arrow);
        float ax = ImGui::CalcTextSize(arrow).x + std::round(4 * s);
        dl->AddText(ImVec2(x + ax, ty), u32(hovered ? p.text : p.muted), FormatRate(rate).c_str());
        x += ax + col;
    };
    speed(icon::Down, downCol, now.down);
    speed(icon::Up, upCol, now.up);
    const char* glyph = config_.netExpanded ? icon::ChevronUp : icon::ChevronDown;
    ImVec2 gs = ImGui::CalcTextSize(glyph);
    dl->AddText(ImVec2(end.x - pad - gs.x, std::round(start.y + (lineH0 - gs.y) / 2)), u32(hovered ? p.text : p.muted), glyph);

    if (config_.netExpanded) {
        ImVec2 g0(start.x + pad, start.y + lineH0), g1(end.x - pad, end.y - pad);
        dl->AddLine(ImVec2(g0.x, g1.y), ImVec2(g1.x, g1.y), u32(p.frame), std::max(1.0f, s));
        const auto& rates = hist.Rates();
        double top = GraphTop(hist.Peak());
        float step = (g1.x - g0.x) / float(NetHistory::kKeep - 1);
        auto at = [&](size_t i, double v) {
            float px = g1.x - step * float(rates.size() - 1 - i);
            float py = g1.y - (g1.y - g0.y) * float(std::min(1.0, v / top));
            return ImVec2(px, py);
        };
        ImVec4 area = downCol;
        area.w *= 0.25f;
        for (size_t i = 1; i < rates.size(); i++) {
            ImVec2 a = at(i - 1, rates[i - 1].down), b = at(i, rates[i].down);
            dl->AddQuadFilled(ImVec2(a.x, g1.y), a, b, ImVec2(b.x, g1.y), u32(area));
        }
        for (int dir = 0; dir < 2; dir++) {
            std::vector<ImVec2> pts;
            for (size_t i = 0; i < rates.size(); i++) pts.push_back(at(i, dir == 0 ? rates[i].down : rates[i].up));
            if (pts.size() > 1)
                dl->AddPolyline(pts.data(), int(pts.size()), u32(dir == 0 ? downCol : upCol), 0, std::max(1.0f, 1.5f * s));
        }
        // The top's value, small, in the corner.
        std::string label = FormatRate(top);
        dl->AddText(ImVec2(g0.x, g0.y), u32(mix(p.muted, p.card, 0.3f)), label.c_str());
    }
    ImGui::SetCursorScreenPos(start);
    ImGui::Dummy(ImVec2(width, h));
    ImGui::PopFont();
    bevel(start, end);
    ImGui::PopID();
}

// sky draws a strip of countryside under the sky as it is now: the sun
// and moon at their bearing (north at both ends, south in the middle) and
// height, the sun's path for today dotted across, stars at night, and
// sunrise, sunset and the moon's phase beneath.
void App::sky(float width, int64_t t) {
    auto place = ParsePlace(config_.place);
    if (!place) return;
    if (skyDay_.minute != t / 60 || skyDay_.place != config_.place) {
        skyDay_.minute = t / 60;
        skyDay_.place = config_.place;
        std::time_t tt = std::time_t(t);
        std::tm l{};
        localtime_s(&l, &tt);
        l.tm_hour = l.tm_min = l.tm_sec = 0;
        l.tm_isdst = -1;
        int64_t midnight = int64_t(std::mktime(&l));
        l.tm_mday++;
        l.tm_isdst = -1;
        int64_t tomorrow = int64_t(std::mktime(&l));
        skyDay_.sun = SunCrossings(midnight, tomorrow, *place);
        skyDay_.moon = MoonCrossings(t, t + 36 * 3600, *place);  // the next of each
        skyDay_.path.clear();
        for (int64_t s = midnight; s <= tomorrow; s += 600) skyDay_.path.push_back(SunPosition(s, *place));
    }
    Position sun = SunPosition(t, *place), moonAt = MoonPosition(t, *place);
    Moon moon = MoonPhase(t);

    const Palette& p = Colours();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float s = scale_;
    float pad = (compact_ ? 7 : 10) * s;
    ImVec2 start = ImGui::GetCursorScreenPos();
    float landH = landHeight();
    ImVec2 landEnd(start.x + width, start.y + landH);
    float horizon = start.y + std::round(landH * 0.74f);
    auto px = [&](double az) { return start.x + width * float(az / 360); };
    auto py = [&](double alt) { return horizon - (horizon - start.y - 9 * s) * float(alt / 70); };

    // How much it's day, 0 at night to 1, and how near the sun is to the
    // horizon, for a warm glow at either end of the day.
    float day = std::clamp(float((sun.altitude + 6) / 14), 0.0f, 1.0f);
    float dusk = std::clamp(1 - float(std::abs(sun.altitude - 1) / 9), 0.0f, 1.0f);
    // Natural colours, toned towards the theme's card, less so on OLED.
    float strength = config_.oled.black ? 0.4f : 0.7f;
    auto tone = [&](ImVec4 c) { return mix(p.card, c, strength); };
    ImVec4 top = mix(ImVec4(0.03f, 0.05f, 0.13f, 1), ImVec4(0.36f, 0.6f, 0.9f, 1), day);
    ImVec4 bottom = mix(ImVec4(0.1f, 0.13f, 0.26f, 1), ImVec4(0.72f, 0.85f, 0.96f, 1), day);
    bottom = mix(bottom, ImVec4(0.98f, 0.58f, 0.32f, 1), dusk * 0.7f);
    top = mix(top, ImVec4(0.55f, 0.45f, 0.62f, 1), dusk * 0.35f);

    dl->PushClipRect(start, landEnd, true);
    dl->AddRectFilledMultiColor(start, ImVec2(landEnd.x, horizon + 6 * s), u32(tone(top)), u32(tone(top)),
                                u32(tone(bottom)), u32(tone(bottom)));
    // Stars, in the same places every night.
    if (day < 1) {
        unsigned h = 2166136261u;
        for (int i = 0; i < 28; i++) {
            h = (h ^ unsigned(i)) * 16777619u;
            float x = float(h % 1000) / 1000, y = float((h / 1000) % 1000) / 1000;
            float a = (1 - day) * (0.35f + 0.5f * float((h >> 20) % 100) / 100);
            dl->AddCircleFilled(ImVec2(start.x + x * width, start.y + y * (horizon - start.y)), 0.9f * s,
                                u32(ImVec4(1, 1, 1, a * strength)));
        }
    }
    // Today's path, dotted while it's up.
    ImVec4 sunColour = mix(p.warn, ImVec4(1, 0.85f, 0.4f, 1), 0.4f);
    for (const Position& q : skyDay_.path)
        if (q.altitude > 0) dl->AddCircleFilled(ImVec2(px(q.azimuth), py(q.altitude)), 1.1f * s, u32(fade(sunColour, 0.45f)));
    if (sun.altitude > -2) {
        ImVec2 c(px(sun.azimuth), py(sun.altitude));
        dl->AddCircleFilled(c, 14 * s, u32(fade(sunColour, 0.18f)));
        dl->AddCircleFilled(c, 8 * s, u32(sunColour));
    }
    if (moonAt.altitude > -2) {
        // The lit part: the limb down one side, then the terminator, an
        // ellipse, back up. Lit on the right while waxing, seen from the
        // north; the other way round from the south.
        ImVec2 c(px(moonAt.azimuth), py(moonAt.altitude));
        float r = 7 * s;
        float shown = 0.55f + 0.45f * (1 - day);  // fainter by day
        dl->AddCircleFilled(c, r, u32(fade(mix(tone(top), ImVec4(1, 1, 1, 1), 0.15f), shown)));
        float side = (moon.phase < 0.5) != (place->lat < 0) ? 1.0f : -1.0f;
        float k = float(std::cos(2 * 3.14159265 * moon.phase));  // the terminator, as a fraction of the limb
        constexpr int n = 24;
        std::vector<ImVec2> lit;
        for (int i = 0; i <= n; i++) {
            float a = 3.14159265f * float(i) / n;
            lit.push_back(ImVec2(c.x + side * r * std::sin(a), c.y - r * std::cos(a)));
        }
        for (int i = n - 1; i > 0; i--) {
            float a = 3.14159265f * float(i) / n;
            lit.push_back(ImVec2(c.x + side * k * r * std::sin(a), c.y - r * std::cos(a)));
        }
        if (side < 0) std::reverse(lit.begin(), lit.end());  // ImGui fills it only wound one way
        if (moon.lit > 0.01) dl->AddConcavePolyFilled(lit.data(), int(lit.size()), u32(ImVec4(0.96f, 0.95f, 0.88f, shown)));
    }
    // Two lines of hills, darker at night, and a couple of trees.
    float night = 0.55f * (1 - day);
    ImVec4 back = mix(tone(ImVec4(0.38f, 0.55f, 0.38f, 1)), ImVec4(0, 0, 0, 1), night);
    ImVec4 front = mix(tone(ImVec4(0.22f, 0.4f, 0.25f, 1)), ImVec4(0, 0, 0, 1), night);
    auto hill = [&](float u, bool closer) {
        return closer ? horizon + s * (7 + 3 * std::sin(u * 7 + 4) + 1.5f * std::sin(u * 19))
                      : horizon - s * (2 + 3 * std::sin(u * 9 + 1) + 2 * std::sin(u * 23 + 2));
    };
    for (bool closer : {false, true}) {
        float step = 3 * s;
        for (float x = 0; x < width; x += step) {
            float x1 = std::min(x + step, width);
            ImVec2 q[4] = {ImVec2(start.x + x, hill(x / width, closer)), ImVec2(start.x + x1, hill(x1 / width, closer)),
                           ImVec2(start.x + x1, landEnd.y), ImVec2(start.x + x, landEnd.y)};
            dl->AddConvexPolyFilled(q, 4, u32(closer ? front : back));
        }
    }
    for (float u : {0.17f, 0.21f, 0.83f}) {
        float x = start.x + u * width, ground = hill(u, true) + 1 * s;
        float h = (u == 0.21f ? 9 : 12) * s;
        dl->AddRectFilled(ImVec2(x - 0.8f * s, ground - h * 0.35f), ImVec2(x + 0.8f * s, ground), u32(front));
        dl->AddTriangleFilled(ImVec2(x, ground - h), ImVec2(x - h * 0.3f, ground - h * 0.3f),
                              ImVec2(x + h * 0.3f, ground - h * 0.3f), u32(mix(front, ImVec4(0, 0, 0, 1), 0.25f)));
    }
    dl->PopClipRect();

    // Beneath it, on the card: sunrise and sunset, and the moon's phase.
    ImGui::PushFont(fonts_.caption);
    float lineH = ImGui::GetTextLineHeight();
    ImVec2 end(landEnd.x, landEnd.y + std::round(pad * 0.7f) * 2 + lineH);
    dl->AddRectFilled(ImVec2(start.x, landEnd.y), end, u32(p.card));
    float ty = landEnd.y + std::round(pad * 0.7f);
    std::string times = std::string(icon::Up) + " " + clockTime(skyDay_.sun.rise) + "    " + icon::Down + " " +
                        clockTime(skyDay_.sun.set);
    dl->AddText(ImVec2(start.x + pad, ty), u32(p.text), times.c_str());
    const char* phase = PhaseName(moon.phase);
    float pw = ImGui::CalcTextSize(phase).x;
    dl->AddText(ImVec2(end.x - pad - pw, ty), u32(p.muted), phase);
    ImGui::PopFont();
    bevel(start, end);

    ImGui::Dummy(ImVec2(width, end.y - start.y));
    if (ImGui::IsItemHovered()) {
        int len = skyDay_.sun.rise && skyDay_.sun.set ? int(skyDay_.sun.set - skyDay_.sun.rise) / 60 : 0;
        std::string sunLine = sun.altitude > 0 ? "Sun " + std::to_string(int(std::lround(sun.altitude))) + "\xC2\xB0 up"
                                               : std::string("Sun down");
        if (len > 0) sunLine += ", " + std::to_string(len / 60) + "h " + std::to_string(len % 60) + "m of daylight today";
        ImGui::SetTooltip("%s\n%s, %d%% lit\nMoon %s, rises %s, sets %s", sunLine.c_str(), phase,
                          int(std::lround(moon.lit * 100)), moonAt.altitude > 0 ? "up" : "down",
                          clockTime(skyDay_.moon.rise).c_str(), clockTime(skyDay_.moon.set).c_str());
    }
}

// feedHeading is the Recent column's heading, above its scrolling cards,
// with an x at the right to clear them all while the mouse is over the
// column.
void App::feedHeading(float width) {
    const Palette& p = Colours();
    const ImGuiIO& io = ImGui::GetIO();
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushFont(fonts_.heading);
    ImGui::TextColored(p.heading, "Recent");
    ImGui::PopFont();
    float h = ImGui::GetItemRectSize().y;
    ImGui::Dummy(ImVec2(0, 2 * scale_));
    if (model_.Events().empty() || !feedRect_.Contains(io.MousePos)) return;

    float xs = std::round(22 * scale_);
    // In line with the cards' x's.
    float right = at.x + width - 3 * scale_;
    ImRect x(ImVec2(right - xs, std::round(at.y + (h - xs) / 2)), ImVec2(right, std::round(at.y + (h + xs) / 2)));
    bool over = x.Contains(io.MousePos) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (over) dl->AddRectFilled(x.Min, x.Max, u32(p.frame), 4 * scale_);
    ImGui::PushFont(fonts_.chrome);
    ImVec2 g = ImGui::CalcTextSize(icon::Close);
    dl->AddText(ImVec2(std::round(x.GetCenter().x - g.x / 2), std::round(x.GetCenter().y - g.y / 2)),
                u32(over ? p.text : p.muted), icon::Close);
    ImGui::PopFont();
    if (!over) return;
    ImGui::SetTooltip("Clear all");
    if (io.MouseClicked[0]) {
        model_.ClearAll();
        config_.cleared = model_.GetCleared();
        SaveConfig(config_);
    }
}

#ifdef _WIN32
static void copySecret(HWND owner, const std::string& text);
#else
static void copySecret(NativeWindow, const std::string& text);
#endif

// isCodeEvent: a sign-in code from the codes monitor, still holding its code.
static bool isCodeEvent(const Event& e) { return e.key.rfind("code:", 0) == 0 && !e.body.empty(); }

std::vector<const Event*> App::liveCodes() const {
    std::vector<const Event*> out;
    for (const auto& e : model_.Temporary())
        if (isCodeEvent(e)) out.push_back(&e);
    return out;
}

float App::codeRowsHeight() const {
    size_t n = liveCodes().size();
    return n ? n * std::round(22 * scale_) + (n - 1) * std::round(2 * scale_) : 0;
}

// codeRows draws each live sign-in code as one slim row: what it's for on
// the left, the code on the right. Clicking copies the code; right-click
// dismisses it. Nothing moves on hover, so a click can't land on the wrong
// thing. A hairline along the bottom shows the time it has left.
void App::codeRows(float width) {
    std::vector<const Event*> codes = liveCodes();
    if (codes.empty()) return;
    const Palette& p = Colours();
    double t = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    float rowH = std::round(22 * scale_), pad = std::round(8 * scale_);
    int64_t clear = 0;
    for (size_t i = 0; i < codes.size(); i++) {
        const Event& e = *codes[i];
        ImGui::PushID(int(e.id));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + width, a.y + rowH);
        ImGui::InvisibleButton("##code", ImVec2(width, rowH), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        bool over = ImGui::IsItemHovered();
        dl->AddRectFilled(a, b, u32(over ? p.hover : p.card));
        if (over) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            copySecret(hwnd_, e.body);
            copiedCode_ = e.id;
            copiedAt_ = ImGui::GetTime();
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) clear = e.id;

        std::string from = e.title.rfind("Code from ", 0) == 0 ? e.title.substr(10) : e.title;
        std::string shown = e.body;  // "482913" reads as "482 913"; the copy is whole
        if (shown.size() == 6 && shown.find_first_not_of("0123456789") == std::string::npos)
            shown = shown.substr(0, 3) + " " + shown.substr(3);
        bool copied = copiedCode_ == e.id && ImGui::GetTime() - copiedAt_ < 2;

        // The code, right-aligned; "Copied" just left of it for a moment.
        ImGui::PushFont(fonts_.body);
        ImVec2 cs = ImGui::CalcTextSize(shown.c_str());
        float codeX = b.x - pad - cs.x;
        dl->AddText(ImVec2(codeX, std::round(a.y + (rowH - cs.y) / 2)), u32(copied ? p.accent : p.text), shown.c_str());
        ImGui::PopFont();
        ImGui::PushFont(fonts_.caption);
        float ty = std::round(a.y + (rowH - ImGui::GetFontSize()) / 2);
        float labelMax = codeX - 10 * scale_;
        if (copied) {
            ImVec2 ls = ImGui::CalcTextSize("Copied");
            labelMax -= ls.x + 10 * scale_;
            dl->AddText(ImVec2(codeX - 10 * scale_ - ls.x, ty), u32(p.accent), "Copied");
        }
        std::string fitted = fit(from, labelMax - (a.x + pad));
        dl->AddText(ImVec2(a.x + pad, ty), u32(p.muted), fitted.c_str());
        ImGui::PopFont();

        float span = float(std::max<int64_t>(e.expires - e.time, 1));
        float left = std::clamp(float((double(e.expires) - t) / span), 0.0f, 1.0f);
        ImVec4 bar = p.accent;
        bar.w *= 0.7f;
        float h = std::max(1.0f, std::round(1 * scale_));
        dl->AddRectFilled(ImVec2(a.x, b.y - h), ImVec2(a.x + width * left, b.y), u32(bar));
        bevel(a, b);
        ImGui::PopID();
        if (i + 1 < codes.size()) ImGui::Dummy(ImVec2(0, std::round(2 * scale_) - ImGui::GetStyle().ItemSpacing.y));
    }
    if (clear != 0) {
        model_.Clear(clear);
        config_.cleared = model_.GetCleared();
        SaveConfig(config_);
    }
}

// eventCard draws one event as a card, which opens its link when clicked
// and has an x to clear it while hovered; left, from 1 down to 0, draws
// how long a temporary one has left (negative for none). It returns
// whether the x was clicked.
bool App::eventCard(const Event& e, int64_t t, float left) {
    const Palette& p = Colours();
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float pad = (compact_ ? 7 : 10) * scale_;
    ImGui::PushID(int(e.id));
    dl->ChannelsSplit(2);
    dl->ChannelsSetCurrent(1);
    ImVec2 start = ImGui::GetCursorScreenPos();
    float width = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorScreenPos(ImVec2(start.x + pad, start.y + pad * 0.8f));
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(start.x + width - pad - ImGui::GetWindowPos().x);
    ImGui::PushFont(fonts_.caption);
    mutedText(model_.TitleOf(e.monitor) + "  ·  " + Ago(e.time, t));
    ImGui::PopFont();
    // Quiet ones are quieter in Recent; a temporary one is there to be read.
    bool quiet = e.quiet && left < 0;
    ImGui::PushFont(quiet ? fonts_.body : fonts_.heading);
    wrapped(e.title, quiet ? p.muted : p.text);
    ImGui::PopFont();
    if (!e.body.empty()) {
        ImGui::PushFont(fonts_.caption);
        wrapped(e.body, p.muted);
        ImGui::PopFont();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImVec2 end(start.x + width, ImGui::GetItemRectMax().y + pad * 0.8f);
    ImGui::SetCursorScreenPos(start);
    ImGui::InvisibleButton("##event", ImVec2(width, end.y - start.y));

    bool over = ImGui::IsItemHovered();
    // An x in the top-right corner, while the card's hovered, clears it.
    float xs = std::round(22 * scale_);
    float edge = end.x - 3 * scale_;
    ImRect x(ImVec2(edge - xs, start.y + 3 * scale_), ImVec2(edge, start.y + 3 * scale_ + xs));
    bool overX = over && x.Contains(io.MousePos);
    if (over) {
        if (overX) dl->AddRectFilled(x.Min, x.Max, u32(p.frame), 4 * scale_);
        ImGui::PushFont(fonts_.chrome);
        ImVec2 g = ImGui::CalcTextSize(icon::Close);
        dl->AddText(ImVec2(std::round(x.GetCenter().x - g.x / 2), std::round(x.GetCenter().y - g.y / 2)),
                    u32(overX ? p.text : p.muted), icon::Close);
        ImGui::PopFont();
        if (overX) ImGui::SetTooltip("Clear");
    }

    dl->ChannelsSetCurrent(0);
    bool hovered = over && !overX && !e.url.empty();
    dl->AddRectFilled(start, end, u32(hovered ? p.hover : p.card));
    if (e.priority == Priority::High && !e.quiet)
        dl->AddRectFilled(start, ImVec2(start.x + 3 * scale_, end.y), u32(p.accent));
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    bool cleared = false;
    if (ImGui::IsItemClicked()) {
        if (overX) cleared = true;
        else OpenURL(e.url);
    }
    if (left >= 0) {
        // How long it has left, as a bar along the bottom that empties.
        float h = std::max(2.0f, std::round(2 * scale_));
        dl->AddRectFilled(ImVec2(start.x, end.y - h), ImVec2(start.x + (end.x - start.x) * left, end.y), u32(p.accent));
    }
    dl->ChannelsMerge();
    bevel(start, end);
    ImGui::Dummy(ImVec2(0, 1 * scale_));
    ImGui::PopID();
    return cleared;
}

// temporaries draws the temporary events above Recent, under their own
// heading, until each one's time is up.
void App::temporaries() {
    const auto& temp = model_.Temporary();
    // Sign-in codes have their own rows, above the open windows.
    if (std::all_of(temp.begin(), temp.end(), [](const Event& e) { return isCodeEvent(e); })) return;
    const Palette& p = Colours();
    ImGui::PushFont(fonts_.heading);
    ImGui::TextColored(p.heading, "Just now");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 2 * scale_));
    // Fractions of a second, so the bars move smoothly between redraws.
    double t = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    int64_t clear = 0;
    for (const auto& e : temp) {
        if (isCodeEvent(e)) continue;
        float span = float(std::max<int64_t>(e.expires - e.time, 1));
        float left = std::clamp(float((double(e.expires) - t) / span), 0.0f, 1.0f);
        if (eventCard(e, int64_t(t), left)) clear = e.id;
    }
    ImGui::Dummy(ImVec2(0, 10 * scale_));
    if (clear != 0) {
        model_.Clear(clear);
        config_.cleared = model_.GetCleared();
        SaveConfig(config_);
    }
}

void App::feed() {
    const Palette& p = Colours();
    const ImGuiIO& io = ImGui::GetIO();
    const auto& events = model_.Events();
    if (events.empty()) {
        mutedText("Nothing new.");
        return;
    }
    int64_t t = now();
    size_t shown = 0;
    int64_t clear = 0;
    for (const auto& e : events) {
        if (++shown > 150) break;
        if (eventCard(e, t, -1)) clear = e.id;
    }
    if (clear != 0) {
        model_.Clear(clear);
        config_.cleared = model_.GetCleared();
        SaveConfig(config_);
    }
}

void App::openSettings() {
    snprintf(urlBuf_, sizeof(urlBuf_), "%s", config_.url.c_str());
    snprintf(tokenBuf_, sizeof(tokenBuf_), "%s", config_.token.c_str());
    priorityChoice_ = int(std::find(std::begin(kPriorities), std::end(kPriorities), config_.minPriority) - std::begin(kPriorities));
    notifyChoice_ = config_.notify;
    startChoice_ = StartsWithWindows();
    hideTaskbarChoice_ = config_.hideTaskbar;
    winKeyChoice_ = config_.launcherWinKey;
    oledChoice_ = config_.oled;
    catChoice_ = config_.cat;
    snprintf(placeBuf_, sizeof(placeBuf_), "%s", config_.place.c_str());
    themeChoice_ = config_.theme == "retro" ? 1 : 0;
    layoutChoice_ = config_.layout == "ultra" ? 1 : 0;
    relevanceChoice_ = config_.relevance;
    settingsOpen_ = true;
}

// diagnostics shows the background monitors, which feed other panels
// rather than having their own (the mail reader and what it found), each
// collapsed until opened.
void App::diagnostics() {
    std::vector<Snapshot> bg;
    for (const Snapshot& s : model_.Snapshots())
        if (s.background) bg.push_back(s);
    if (bg.empty()) return;
    mutedText("Diagnostics");
    for (const Snapshot& s : bg) {
        if (!ImGui::CollapsingHeader((s.title + "##diag-" + s.monitor).c_str())) continue;
        ImGui::BeginChild(("##diag-body-" + s.monitor).c_str(), ImVec2(0, 260 * scale_), ImGuiChildFlags_Borders);
        if (!s.error.empty()) ImGui::TextColored(ToneColour(Tone::Bad), "%s", s.error.c_str());
        for (const Block& b : s.blocks) block(s.monitor, b);
        if (s.blocks.empty()) mutedText("Nothing to show.");
        ImGui::EndChild();
    }
    ImGui::Dummy(ImVec2(0, 8 * scale_));
}

void App::AskWindow(WindowAsk what) { windowAsk_ = what; }

// windowAsk is the question AskWindow puts: Cancel is the default (Enter or
// Esc), since the window is meant to stay up.
void App::windowAsk() {
    if (windowAsk_ == WindowAsk::None) return;
    if (!ImGui::IsPopupOpen("##windowAsk")) ImGui::OpenPopup("##windowAsk");
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2, io.DisplaySize.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(440 * scale_, io.DisplaySize.x - 32 * scale_), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24 * scale_, 20 * scale_));
    bool open = ImGui::BeginPopupModal("##windowAsk", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                                                   ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    if (!open) {
        windowAsk_ = WindowAsk::None;
        return;
    }
    bool closing = windowAsk_ == WindowAsk::Close;
    ImGui::PushFont(fonts_.title);
    ImGui::TextColored(Colours().heading, closing ? "Close kitchensink?" : "Minimise kitchensink?");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    const char* why;
    if (config_.hideTaskbar)
        why = closing ? "Close hides it and leaves it running in the tray, but the taskbar's hidden, so there's no tray "
                        "icon to bring it back with. Start kitchensink again to get it back."
                      : "The taskbar's hidden, so there's no button to bring it back with. Start kitchensink again to "
                        "get it back.";
    else
        why = closing ? "Close hides it and leaves it running in the tray; its icon there brings it back."
                      : "Its taskbar button brings it back.";
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(why);
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, 8 * scale_));

    const ImGuiStyle& st = ImGui::GetStyle();
    float w = ImGui::GetContentRegionAvail().x;
    float bw = 96 * scale_;
    int n = closing ? 3 : 2;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + w - (bw * n + st.ItemSpacing.x * (n - 1)));
    auto done = [&] {
        windowAsk_ = WindowAsk::None;
        ImGui::CloseCurrentPopup();
    };
#ifdef _WIN32
    if (closing) {
        if (ImGui::Button("Quit", ImVec2(bw, 0))) {
            done();
            QuitApp(hwnd_);
        }
        ImGui::SameLine();
        if (ImGui::Button("Hide", ImVec2(bw, 0))) {
            done();
            HideMainWindow(hwnd_);
        }
    } else if (ImGui::Button("Minimise", ImVec2(bw, 0))) {
        done();
        MinimiseWindow(hwnd_);
    }
#endif
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, Colours().accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, fade(Colours().accent, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    if (ImGui::Button("Cancel", ImVec2(bw, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape) ||
        ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))
        done();
    ImGui::PopStyleColor(3);
    ImGui::EndPopup();
}

void App::settings() {
    if (settingsOpen_ && windowAsk_ == WindowAsk::None && !ImGui::IsPopupOpen("Settings")) ImGui::OpenPopup("Settings");
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2, io.DisplaySize.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(520 * scale_, io.DisplaySize.x - 32 * scale_), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24 * scale_, 20 * scale_));
    bool open = ImGui::BeginPopupModal("Settings", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    if (!open) return;
    ImGui::PushFont(fonts_.title);
    ImGui::TextColored(Colours().heading, "Settings");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * scale_));

    float w = ImGui::GetContentRegionAvail().x;
    mutedText("Server address");
    ImGui::SetNextItemWidth(w);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::InputTextWithHint("##url", "https://example.com/kitchensink", urlBuf_, sizeof(urlBuf_));
    mutedText("Token");
    ImGui::SetNextItemWidth(w);
    ImGui::InputText("##token", tokenBuf_, sizeof(tokenBuf_), ImGuiInputTextFlags_Password);
    ImGui::Dummy(ImVec2(0, 4 * scale_));

    ImGui::Checkbox(kNotifyLabel, &notifyChoice_);
    ImGui::BeginDisabled(!notifyChoice_);
    mutedText("Notify me about");
    ImGui::SetNextItemWidth(w);
    ImGui::Combo("##priority", &priorityChoice_, kPriorityNames, IM_ARRAYSIZE(kPriorityNames));
    ImGui::EndDisabled();
    ImGui::Checkbox(kStartLabel, &startChoice_);
#ifdef _WIN32
    ImGui::Checkbox("Hide the Windows taskbar", &hideTaskbarChoice_);
    ImGui::SameLine();
    ImGui::PushFont(fonts_.caption);
    ImGui::AlignTextToFramePadding();
    mutedText("open windows, pins and the tray are here instead");
    ImGui::PopFont();
    ImGui::Checkbox("The Windows key opens the launcher", &winKeyChoice_);
    ImGui::SameLine();
    ImGui::PushFont(fonts_.caption);
    ImGui::AlignTextToFramePadding();
    mutedText("instead of Start, while kitchensink runs");
    ImGui::PopFont();
    if (!config_.launcherHidden.empty()) {
        char label[64];
        std::snprintf(label, sizeof label, "Show the %zu app%s hidden from the launcher", config_.launcherHidden.size(),
                      config_.launcherHidden.size() == 1 ? "" : "s");
        if (ImGui::SmallButton(label)) {
            config_.launcherHidden.clear();
            SaveConfig(config_);
            launchBuilt_ = -1e9;
        }
    }
#endif
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    mutedText("Theme");
    static const char* kThemes[] = {kSystemThemeLabel, "Retro (the 90s Weather Channel)"};
    ImGui::SetNextItemWidth(w);
    ImGui::Combo("##theme", &themeChoice_, kThemes, IM_ARRAYSIZE(kThemes));
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    mutedText("OLED care, against burn-in");
    auto care = [&](const char* label, bool* on, const char* what) {
        ImGui::Checkbox(label, on);
        ImGui::SameLine();
        ImGui::PushFont(fonts_.caption);
        ImGui::AlignTextToFramePadding();
        mutedText(what);
        ImGui::PopFont();
    };
    care("Shift", &oledChoice_.shift, "moves everything a few pixels every three minutes");
    ImGui::BeginDisabled(themeChoice_ == 1);
    care("True black", &oledChoice_.black, themeChoice_ == 1 ? "not with the retro theme" : "a black theme with dimmer text and borders");
    ImGui::EndDisabled();
    care("Dim when idle", &oledChoice_.dim, "after ten minutes without the mouse over the window");
    care("Swap sides", &oledChoice_.swap, "moves the Recent column across every other hour");
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    mutedText("Layout");
    static const char* kLayouts[] = {"By window size", "Ultra compact (a closed panel is one slim line)"};
    ImGui::SetNextItemWidth(w);
    ImGui::Combo("##layout", &layoutChoice_, kLayouts, IM_ARRAYSIZE(kLayouts));
    ImGui::Checkbox("Order by what's new", &relevanceChoice_);
    ImGui::SameLine();
    ImGui::PushFont(fonts_.caption);
    ImGui::AlignTextToFramePadding();
    mutedText("news rises; nothing new for 12 hours sinks and fades");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    ImGui::Checkbox("Cat", &catChoice_);
    ImGui::SameLine();
    ImGui::PushFont(fonts_.caption);
    ImGui::AlignTextToFramePadding();
    mutedText("a black cat asleep above the Recent column");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * scale_));
    mutedText("Where you are, for the sun and moon under Recent");
    ImGui::SetNextItemWidth(w);
    ImGui::InputTextWithHint("##place", "latitude, longitude, e.g. 51.5, -0.12", placeBuf_, sizeof(placeBuf_));
    bool placeOK = placeBuf_[0] == '\0' || ParsePlace(placeBuf_);
    if (!placeOK) {
        ImGui::PushFont(fonts_.caption);
        ImGui::TextColored(ToneColour(Tone::Bad), "Two numbers, latitude then longitude, with a comma between");
        ImGui::PopFont();
    }
    ImGui::Dummy(ImVec2(0, 8 * scale_));
    diagnostics();

    bool configured = !config_.url.empty() && !config_.token.empty();
    const ImGuiStyle& st = ImGui::GetStyle();
    float bw = 96 * scale_;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + w - (configured ? bw * 2 + st.ItemSpacing.x : bw));
    if (configured) {
        if (ImGui::Button("Cancel", ImVec2(bw, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            settingsOpen_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
    }
    ImGui::PushStyleColor(ImGuiCol_Button, Colours().accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, fade(Colours().accent, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    if (ImGui::Button("Save", ImVec2(bw, 0)) || ImGui::IsKeyPressed(ImGuiKey_Enter)) {
        Config c = config_;
        c.url = urlBuf_;
        c.token = tokenBuf_;
        c.notify = notifyChoice_;
        c.oled = oledChoice_;
        c.cat = catChoice_;
        if (placeOK) c.place = placeBuf_;
        c.theme = themeChoice_ == 1 ? "retro" : "";
        c.layout = layoutChoice_ == 1 ? "ultra" : "";
        c.relevance = relevanceChoice_;
        c.hideTaskbar = hideTaskbarChoice_;
        c.launcherWinKey = winKeyChoice_;
        c.minPriority = kPriorities[std::clamp(priorityChoice_, 0, 2)];
        bool reconnect = c.url != config_.url || c.token != config_.token;
        config_ = c;
        SaveConfig(config_);
        SetStartWithWindows(startChoice_);
        applyTaskbar();
        bool wasRetro = Colours().retro;
        ApplyTheme(theme(), scale_, compact_);
        if (Colours().retro != wasRetro) fontsDirty_ = true;
        if (reconnect) {
            model_ = Model();
            client_->Start(config_.url, config_.token);
        }
        settingsOpen_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::EndPopup();
}

// ShellEvent: a window came, went or changed; draw again to show it.
void App::ShellEvent(unsigned code, uintptr_t window) { windows_->ShellEvent(code, window); }

void App::TaskbarCreated() {
    tray_->Refresh();
    if (config_.hideTaskbar) taskbar_.Hide(nullptr);
}

void App::RestoreTaskbar() { taskbar_.Restore(config_.taskbarAutoHide); }

void App::applyTaskbar() {
    if (config_.hideTaskbar) {
        bool was = config_.taskbarAutoHide;
        taskbar_.Hide(&was);
        if (was != config_.taskbarAutoHide) {
            config_.taskbarAutoHide = was;
            SaveConfig(config_);
        }
    } else {
        taskbar_.Restore(config_.taskbarAutoHide);
    }
}

bool App::NoActivate(float x, float y) const {
    for (const ImRect& r : noActivate_)
        if (r.Contains(ImVec2(x, y))) return true;
    return false;
}

// pinButtons draws the title bar's pinned apps as the taskbar would,
// fainter while not running.
// A click brings the app's window up
// (the next one, if one's in front already; minimises it if it's the only
// one), or starts it; a middle click starts another. Windows Terminal is
// drawn, like Mango beside it; the rest are their own icons.
float App::pinButtons(float right, float mid) {
    const Palette& p = Colours();
    const auto& pins = launcher_.BarPins();
    float size = ImGui::GetFrameHeight(), icon = std::round(size * 0.64f);
    ImVec2 origin = ImGui::GetWindowPos();
    float left = right - size * float(pins.size());
    uintptr_t front = windows_->Front();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < pins.size(); i++) {
        const PinnedApp& pin = pins[i];
        ImGui::PushID(int(i));
        ImGui::SetCursorPos(ImVec2(left + size * float(i) - origin.x, mid - size / 2));
        ImVec2 min = ImGui::GetCursorScreenPos(), max(min.x + size, min.y + size);
        bool pressed = ImGui::InvisibleButton("##pin", ImVec2(size, size),
                                              ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        bool hovered = ImGui::IsItemHovered();
        noDrag_.push_back(ImRect(min, max));
        noActivateNext_.push_back(ImRect(min, max));
        std::vector<uintptr_t> mine = PinWindows(pin.kind, pin.target, openWindows_);
        if (pressed) {
            if (ImGui::GetIO().MouseReleased[ImGuiMouseButton_Middle] || mine.empty()) {
                launcher_.Start(pin);
            } else if (uintptr_t t = PinTarget(mine, front, windows_->LastActive())) {
                windows_->Show(t);
            } else {
                windows_->Minimise(front);
            }
        }
        if (hovered)
            dl->AddRectFilled(min, max, ImGui::GetColorU32(ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
                              ImGui::GetStyle().FrameRounding);
        if (pin.terminal) {
            DrawTerminalIcon(dl, min, size, hovered, p.muted, p.bg, mine.empty());
        } else if (const Texture* t = launcher_.PinIcon(pin, *images_)) {
            ImVec2 a(std::round(min.x + (size - icon) / 2), std::round(min.y + (size - icon) / 2));
            ImVec4 tint = hovered || !mine.empty() ? ImVec4(1, 1, 1, 1) : ImVec4(1, 1, 1, 0.5f);
            dl->AddImage((ImTextureID)(intptr_t)t->srv, a, ImVec2(a.x + icon, a.y + icon), ImVec2(0, 0), ImVec2(1, 1),
                         u32(tint));
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
            if (mine.empty()) ImGui::SetTooltip("%s", pin.name.c_str());
            else ImGui::SetTooltip("%s\nMiddle-click for a new window", pin.name.c_str());
        }
        ImGui::PopID();
    }
    return left;
}

// drawable drops the characters the current font hasn't (e.g. the symbols
// apps put at the start of titles), and the spaces they leave at the start.
static std::string drawable(const std::string& s) {
    ImFont* font = ImGui::GetFont();
    std::string out;
    for (const char* p = s.c_str(); *p;) {
        unsigned int c = 0;
        int n = ImTextCharFromUtf8(&c, p, nullptr);
        if (n <= 0) break;
        if (c < 0x80 || font->FindGlyphNoFallback(ImWchar(c))) out.append(p, size_t(n));
        p += n;
    }
    size_t start = out.find_first_not_of(' ');
    return start == std::string::npos ? "" : out.substr(start);
}

// windowsBar lists the open windows, as the taskbar's buttons were: a slim
// line each with its icon and title, the one in front marked, flashing ones
// in the warning colour. A click brings a window up, or minimises it if
// it's in front; a middle click closes it; right-click for the rest. Ten
// lines at most, then it scrolls.
float App::windowsBarHeight(size_t windows) {
    if (windows == 0) return 0;
    ImGui::PushFont(fonts_.caption);
    float rowH = std::round(ImGui::GetTextLineHeight() + (compact_ ? 7 : 9) * scale_);
    ImGui::PopFont();
    return rowH * float(std::min<size_t>(windows, 10)) + std::round(3 * scale_) * 2;
}

void App::windowsBar(const std::vector<OpenWindow>& list, float width) {
    if (list.empty()) return;
    const Palette& p = Colours();
    float s = scale_;
    ImGui::PushFont(fonts_.caption);
    float lineH = ImGui::GetTextLineHeight();
    float rowH = std::round(lineH + (compact_ ? 7 : 9) * s), pad = (compact_ ? 6 : 8) * s;
    float iconSize = std::round(16 * s), inset = std::round(3 * s);
    float h = windowsBarHeight(list.size());
    uintptr_t front = windows_->Front();
    // Centre the caps, not the line box: the line box has room for
    // descenders, so centring it puts the title visibly low in its row.
    float capMid = lineH / 2;
    if (const ImFontGlyph* g = ImGui::GetFont()->FindGlyphNoFallback('H'))
        capMid = (g->Y0 + g->Y1) / 2 * ImGui::GetFontSize() / ImGui::GetFont()->FontSize;

    ImGui::PushID("##windows");
    ImGui::PushStyleColor(ImGuiCol_ChildBg, p.card);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, inset));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::BeginChild("##list", ImVec2(width, h), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar);
    ImVec2 cardMin = ImGui::GetWindowPos();
    noActivateNext_.push_back(ImRect(cardMin, ImVec2(cardMin.x + width, cardMin.y + h)));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rowW = width - inset * 2;
    bool menuOpen = ImGui::IsPopupOpen("##windowMenu"), openMenu = false;
    for (const OpenWindow& w : list) {
        ImGui::PushID((void*)w.id);
        ImGui::SetCursorPosX(inset);
        ImVec2 at = ImGui::GetCursorScreenPos();
        bool pressed = ImGui::InvisibleButton("##row", ImVec2(rowW, rowH),
                                              ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                                                  ImGuiButtonFlags_MouseButtonMiddle);
        bool hovered = ImGui::IsItemHovered();
        bool isFront = w.id == front, flashing = windows_->Flashing(w.id);
        ImVec2 end(at.x + rowW, at.y + rowH);
        float round = 3 * s;
        if (flashing) dl->AddRectFilled(at, end, u32(mix(p.card, p.warn, hovered ? 0.4f : 0.3f)), round);
        else if (isFront) dl->AddRectFilled(at, end, u32(mix(p.card, p.accent, hovered ? 0.3f : 0.2f)), round);
        else if (hovered) dl->AddRectFilled(at, end, ImGui::GetColorU32(ImGuiCol_ButtonHovered), round);
        float x = at.x + pad;
        if (const Texture* t = windows_->Icons().Get(w.icon, *images_)) {
            ImVec2 a(x, std::round(at.y + (rowH - iconSize) / 2));
            dl->AddImage((ImTextureID)(intptr_t)t->srv, a, ImVec2(a.x + iconSize, a.y + iconSize), ImVec2(0, 0),
                         ImVec2(1, 1), w.minimised && !hovered ? u32(ImVec4(1, 1, 1, 0.55f)) : IM_COL32_WHITE);
        }
        x += iconSize + pad;
        std::string clean = drawable(w.title), title = fit(clean, end.x - pad - x);
        ImVec4 col = flashing ? p.text : w.minimised ? p.muted : p.text;
        dl->AddText(ImVec2(x, std::round(at.y + rowH / 2 - capMid)), u32(col), title.c_str());
        if (pressed) {
            const ImGuiIO& io = ImGui::GetIO();
            if (io.MouseReleased[ImGuiMouseButton_Middle]) windows_->Close(w.id);
            else if (io.MouseReleased[ImGuiMouseButton_Right]) windowMenu_ = w.id, openMenu = true;
            else windows_->Click(w.id);
        }
        if (hovered && !menuOpen && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) &&
            title != clean)
            ImGui::SetTooltip("%s", clean.c_str());
        ImGui::PopID();
    }
    if (openMenu) ImGui::OpenPopup("##windowMenu");
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * s, 6 * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * s, 4 * s));
    if (ImGui::BeginPopup("##windowMenu")) {
        auto it = std::find_if(list.begin(), list.end(), [&](const OpenWindow& w) { return w.id == windowMenu_; });
        if (it == list.end()) {
            ImGui::CloseCurrentPopup();
        } else {
            ImGui::TextColored(p.muted, "%s", fit(drawable(it->title), 260 * s).c_str());
            ImGui::Separator();
            if (ImGui::MenuItem(it->minimised ? "Restore" : "Bring to front")) windows_->Show(it->id);
            if (ImGui::MenuItem("Minimise", nullptr, false, !it->minimised)) windows_->Minimise(it->id);
            if (ImGui::MenuItem("Maximise")) windows_->Maximise(it->id);
            ImGui::Separator();
            if (ImGui::MenuItem("Close", "middle-click")) windows_->Close(it->id);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    bevel(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    ImGui::PopID();
    ImGui::PopFont();
}

// trayBar shows the tray's icons in a card above the brightness slider:
// clicks go to each icon's app as Explorer would send them, so their menus
// and windows open as from the tray. The chevron cuts it to one slim line.
float App::trayBarHeight(size_t icons, float width) {
    if (icons == 0) return 0;
    float s = scale_;
    float slimH = std::round(fonts_.caption->FontSize + (compact_ ? 8 : 10) * s);
    if (config_.trayCollapsed) return slimH;
    float pad = (compact_ ? 6 : 8) * s, cell = std::round(26 * s);
    int perRow = std::max(1, int((width - pad - cell) / cell));  // beside the chevron, a cell wide
    int rows = (int(icons) + perRow - 1) / perRow;
    return std::max(slimH, rows * cell + std::round(3 * s) * 2);
}

void App::trayBar(const std::vector<TrayIcon>& icons, float width) {
    if (icons.empty()) return;
    const Palette& p = Colours();
    float s = scale_;
    ImGui::PushID("##tray");
    ImGui::PushFont(fonts_.caption);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float lineH = ImGui::GetTextLineHeight();
    float slimH = std::round(fonts_.caption->FontSize + (compact_ ? 8 : 10) * s);
    float pad = (compact_ ? 6 : 8) * s;
    float cell = std::round(26 * s), iconSize = std::round(16 * s);
    float chevW = std::round(cell);
    bool collapsed = config_.trayCollapsed;
    // Icons wrap in rows beside the chevron.
    int perRow = std::max(1, int((width - pad - chevW) / cell));
    float inset = std::round(3 * s);
    float h = trayBarHeight(icons.size(), width);
    ImVec2 start = ImGui::GetCursorScreenPos(), end(start.x + width, start.y + h);
    dl->AddRectFilled(start, end, u32(p.card));
    noActivateNext_.push_back(ImRect(start, end));

    // The chevron, at the top right.
    ImVec2 cMin(end.x - chevW, start.y), cMax(end.x, start.y + slimH);
    ImGui::SetCursorScreenPos(cMin);
    bool toggle = ImGui::InvisibleButton("##chevron", ImVec2(chevW, slimH));
    bool chevHover = ImGui::IsItemHovered();
    if (collapsed) {
        // The whole line opens it.
        ImGui::SetCursorScreenPos(start);
        toggle = ImGui::InvisibleButton("##line", ImVec2(width - chevW, h)) || toggle;
        chevHover = chevHover || ImGui::IsItemHovered();
        char label[32];
        std::snprintf(label, sizeof label, "Tray (%d)", int(icons.size()));
        dl->AddText(ImVec2(start.x + pad, std::round(start.y + (h - lineH) / 2)), u32(chevHover ? p.text : p.muted), label);
    }
    const char* glyph = collapsed ? icon::ChevronUp : icon::ChevronDown;
    ImVec2 gs = ImGui::CalcTextSize(glyph);
    dl->AddText(ImVec2(std::round(cMin.x + (chevW - gs.x) / 2), std::round(cMin.y + (slimH - gs.y) / 2)),
                u32(chevHover ? p.text : p.muted), glyph);
    if (chevHover && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip(collapsed ? "Show the tray" : "Collapse the tray");
    if (toggle) {
        config_.trayCollapsed = !collapsed;
        SaveConfig(config_);
    }

    if (!collapsed) {
        const ImGuiIO& io = ImGui::GetIO();
        for (size_t i = 0; i < icons.size(); i++) {
            const TrayIcon& t = icons[i];
            int r = int(i) / perRow, c = int(i) % perRow;
            ImVec2 a(start.x + std::round(pad / 2) + c * cell, start.y + inset + r * cell);
            ImGui::PushID(int(i));
            ImGui::SetCursorScreenPos(a);
            ImGui::InvisibleButton("##icon", ImVec2(cell, cell),
                                   ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            bool hovered = ImGui::IsItemHovered();
            if (hovered) {
                dl->AddRectFilled(a, ImVec2(a.x + cell, a.y + cell), ImGui::GetColorU32(ImGuiCol_ButtonHovered), 3 * s);
                int px = 0, py = 0;
                ScreenCursor(&px, &py);
                for (int b = 0; b < 2; b++) {
                    TrayButton button = b == 0 ? TrayButton::Left : TrayButton::Right;
                    if (ImGui::IsMouseClicked(b))
                        tray_->Press(t, button, ImGui::IsMouseDoubleClicked(b) ? TrayPress::Double : TrayPress::Down, px, py);
                    if (ImGui::IsMouseReleased(b) && ImGui::IsItemDeactivated()) tray_->Press(t, button, TrayPress::Up, px, py);
                }
                if (!t.tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && !io.MouseDown[0] && !io.MouseDown[1])
                    ImGui::SetTooltip("%s", t.tip.c_str());
            }
            if (const Texture* tex = tray_->Store().Get(t.icon, *images_)) {
                ImVec2 ia(std::round(a.x + (cell - iconSize) / 2), std::round(a.y + (cell - iconSize) / 2));
                dl->AddImage((ImTextureID)(intptr_t)tex->srv, ia, ImVec2(ia.x + iconSize, ia.y + iconSize));
            }
            ImGui::PopID();
        }
    }
    ImGui::SetCursorScreenPos(start);
    ImGui::Dummy(ImVec2(width, h));
    bevel(start, end);
    ImGui::PopFont();
    ImGui::PopID();
}

}  // namespace ks
