// The launcher, Start's stand-in: the Windows key (or Ctrl+Esc) opens it in
// the middle of the screen, a search box over the favourites, the most
// used apps and then every app A-Z; typing narrows it to the best matches.
// It lists apps only: Start's own (Store apps too), the apps menu's, the
// pins and the games, never files, documents or web searches. Windows only.
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <ctime>

#include "app.h"
#include "imgui_internal.h"
#include "net.h"
#include "winutil.h"

namespace ks {

namespace {

ImU32 col(const ImVec4& c) { return ImGui::ColorConvertFloat4ToU32(c); }

ImVec4 blend(const ImVec4& a, const ImVec4& b, float k) {
    return ImVec4(a.x + (b.x - a.x) * k, a.y + (b.y - a.y) * k, a.z + (b.z - a.z) * k, a.w + (b.w - a.w) * k);
}

// clip shortens s with an ellipsis to fit width in the current font.
std::string clip(const std::string& s, float width) {
    if (ImGui::CalcTextSize(s.c_str()).x <= width) return s;
    std::string out = s;
    while (!out.empty()) {
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
        if (!out.empty()) out.pop_back();
        while (!out.empty() && out.back() == ' ') out.pop_back();
        if (ImGui::CalcTextSize((out + "\xE2\x80\xA6").c_str()).x <= width) return out + "\xE2\x80\xA6";
    }
    return "\xE2\x80\xA6";
}

bool pressed(ImGuiKey k) { return ImGui::IsKeyPressed(k, ImGuiInputFlags_Repeat, ImGuiKeyOwner_Any); }
// once is a key's press only, not its repeats: Esc and Enter.
bool once(ImGuiKey k) { return ImGui::IsKeyPressed(k, ImGuiInputFlags_None, ImGuiKeyOwner_Any); }

constexpr int kMostUsed = 8;      // rows under "Most used"
constexpr int kTileColumns = 6;   // favourites to a row
constexpr int kMaxResults = 60;
const char* kExplorerID = "Microsoft.Windows.Explorer";

int64_t unixNow() { return int64_t(std::time(nullptr)); }

}  // namespace

void App::saveLauncher() {
    PruneUses(config_.launcherUse, unixNow());
    SaveConfig(config_);
}

// buildLaunchItems merges every source into launchItems_ when one of them
// has changed (Start's list, the games, the apps menu, the pins, what's
// hidden), else at most every few seconds.
void App::buildLaunchItems() {
    double t = ImGui::GetTime();
    std::vector<LaunchApp> apps = shownApps();
    std::vector<Game> games = games_.List();
    size_t sources = apps.size() * 1000003 + games.size() * 1009 + launcher_.Pins().size() * 31 +
                     config_.launcherHidden.size() * 7 + (config_.hideApps ? 1 : 0);
    if (launchGen_ == startApps_.Generation() && sources == launchSources_ && t - launchBuilt_ < 5) return;
    launchGen_ = startApps_.Generation();
    launchSources_ = sources;
    launchBuilt_ = t;

    std::vector<LaunchItem> items = startApps_.Items();
    launchApps_.clear();
    launchPins_.clear();
    launchGames_.clear();
    std::set<std::string> hidden(config_.launcherHidden.begin(), config_.launcherHidden.end());
    // Private apps stay out while they're hidden from the apps menu, Start's
    // entries for them too.
    if (config_.hideApps)
        for (const auto& a : launcher_.Installed())
            if (std::find(config_.privateApps.begin(), config_.privateApps.end(), a.name) != config_.privateApps.end())
                hidden.insert("exe:" + Narrow(LowerPath(a.path)));
    for (const auto& a : apps) {
        LaunchItem it;
        it.kind = LaunchKind::App;
        it.name = a.name;
        it.exe = Narrow(LowerPath(a.path));
        it.key = "exe:" + it.exe;
        it.open = Narrow(a.path);
        it.workDir = Narrow(a.path.substr(0, a.path.find_last_of(L"\\/")));
        it.source = a.name;
        launchApps_[it.key] = a;
        items.push_back(std::move(it));
    }
    auto addPin = [&](const PinnedApp& pin) {
        LaunchItem it;
        it.kind = LaunchKind::Pin;
        it.name = pin.name;
        it.open = Narrow(pin.open);
        it.args = Narrow(pin.args);
        switch (pin.kind) {
        case PinKind::Explorer:
            it.key = std::string("aumid:") + kExplorerID;
            it.appID = kExplorerID;
            break;
        case PinKind::AppID:
            it.key = "aumid:" + pin.target;
            it.appID = pin.target;
            it.family = PinFamily(pin.target);
            it.store = true;
            break;
        case PinKind::Shortcut:
            it.exe = pin.target;
            it.key = pin.target.empty() ? "lnk:" + pin.spec : "exe:" + pin.target;
            if (!pin.target.empty()) {
                std::string dir = pin.target.substr(0, pin.target.find_last_of("\\/"));
                it.workDir = dir;
            }
            break;
        }
        it.source = pin.spec;
        launchPins_[it.key] = pin;
        items.push_back(std::move(it));
    };
    for (const auto& pin : launcher_.Pins()) addPin(pin);
    for (const auto& pin : launcher_.BarPins()) addPin(pin);
    for (const auto& g : games) {
        if (std::find(config_.hiddenGames.begin(), config_.hiddenGames.end(), g.name) != config_.hiddenGames.end()) continue;
        LaunchItem it;
        it.kind = LaunchKind::Game;
        it.name = g.name;
        it.key = "game:" + g.found;
        it.dir = g.dir;
        it.family = g.family;
        it.source = g.found;
        launchGames_[it.key] = g;
        items.push_back(std::move(it));
    }
    launchItems_ = MergeLaunchItems(std::move(items), hidden);

    // The favourites start as the apps menu's pins.
    if (!config_.launcherFavouritesSet && !launcher_.Pins().empty()) {
        config_.launcherFavourites.clear();
        for (const auto& pin : launcher_.Pins())
            for (const auto& [key, p] : launchPins_)
                if (p.spec == pin.spec) config_.launcherFavourites.push_back(key);
        config_.launcherFavouritesSet = true;
        saveLauncher();
    }
}

const Texture* App::launchIcon(const LaunchItem& it) {
    switch (it.kind) {
    case LaunchKind::Game: {
        auto g = launchGames_.find(it.key);
        return g == launchGames_.end() ? nullptr : games_.Icon(g->second, *images_);
    }
    case LaunchKind::App: {
        auto a = launchApps_.find(it.key);
        return a == launchApps_.end() ? nullptr : images_->Get(launcher_.Icon(a->second, *images_, 64));
    }
    case LaunchKind::Pin: {
        auto p = launchPins_.find(it.key);
        // Windows Terminal's pin has no icon of its own (the title bar
        // draws it): Start's has.
        if (p != launchPins_.end() && !p->second.terminal)
            if (const Texture* t = launcher_.PinIcon(p->second, *images_)) return t;
        break;
    }
    case LaunchKind::Shell: break;
    }
    if (!it.iconFrom.empty()) return startApps_.Icon(it, *images_);
    // A pin or app that took in Start's entry: Start's icon, by its key.
    for (const auto& a : it.aliases)
        if (a.rfind("aumid:", 0) == 0) {
            LaunchItem s;
            s.key = a;
            std::string id = a.substr(6);
            bool store = id.find('!') != std::string::npos && id.find('\\') == std::string::npos;
            s.iconFrom = store ? "appid:" + id : "shell:AppsFolder\\" + id;
            return startApps_.Icon(s, *images_);
        }
    if (!it.appID.empty()) {
        LaunchItem s;
        s.key = it.key;
        s.iconFrom = it.store ? "appid:" + it.appID : "shell:AppsFolder\\" + it.appID;
        return startApps_.Icon(s, *images_);
    }
    return nullptr;
}

// launchWindow is the item's open window, the one used last, or 0.
uintptr_t App::launchWindow(const LaunchItem& it) const {
    std::vector<uintptr_t> mine;
    auto g = launchGames_.find(it.key);
    for (const auto& w : openWindows_) {
        bool match = false;
        if (g != launchGames_.end()) {
            match = GameOwns(g->second, w.match.exe, w.match.family);
        } else if (it.appID == kExplorerID) {
            match = w.match.cls == "CabinetWClass";
        } else if (!it.family.empty()) {
            match = Lower(w.match.family) == Lower(it.family);
        } else if (!it.exe.empty() && !IsHostExe(it.exe)) {
            match = w.match.exe == it.exe;
        }
        if (match) mine.push_back(w.id);
    }
    return PinTarget(mine, 0, windows_->LastActive());
}

void App::launch(const LaunchItem& it, bool fresh, bool admin) {
    AddUse(config_.launcherUse, it.key, 1, unixNow());
    saveLauncher();
    if (!fresh && !admin) {
        if (uintptr_t w = launchWindow(it)) {
            windows_->Show(w);
            return;
        }
    }
    if (it.kind == LaunchKind::Game) {
        auto g = launchGames_.find(it.key);
        if (g != launchGames_.end()) games_.Start(g->second);
        return;
    }
    StartApps::Launch(it, admin);
}

void App::takeLaunchSeed() {
    if (config_.launcherSeeded) return;
    UseMap seed;
    if (!startApps_.TakeSeed(seed)) return;
    int64_t t = unixNow();
    for (const auto& [key, u] : seed) {
        Use& have = config_.launcherUse[key];
        if (Decayed(u, t) > Decayed(have, t)) have = u;
    }
    config_.launcherSeeded = true;
    saveLauncher();
}

void App::noteLaunchUse() {
    takeLaunchSeed();
    double t = TickMs() / 1000.0;
    if (t - useChecked_ < 60) return;
    useChecked_ = t;
    uintptr_t front = windows_->Front();
    if (!front) return;
    int day = int(unixNow() / 86400);
    if (day != usedDay_) usedDay_ = day, usedToday_.clear();
    std::vector<OpenWindow> list = windows_->List();
    auto w = std::find_if(list.begin(), list.end(), [&](const OpenWindow& o) { return o.id == front; });
    if (w == list.end()) return;
    buildLaunchItems();
    for (const auto& it : launchItems_) {
        if (it.kind == LaunchKind::Game) continue;  // counted by their play days
        bool match = !it.family.empty() ? Lower(w->match.family) == Lower(it.family)
                                        : !it.exe.empty() && !IsHostExe(it.exe) && w->match.exe == it.exe;
        if (!match) continue;
        if (usedToday_.insert(it.key).second) {
            AddUse(config_.launcherUse, it.key, 0.5, unixNow());
            saveLauncher();
        }
        break;
    }
}

void App::LauncherOpened() {
    search_ = LauncherSearch();
    startApps_.Scan();
    games_.Scan();
    if (!config_.launcherSeeded) startApps_.Seed();
}

void App::launcherMenu(const LaunchItem& it, int fav) {
    if (!ImGui::BeginPopupContextItem("##launchMenu")) return;
    auto& favs = config_.launcherFavourites;
    if (fav >= 0) {
        if (ImGui::MenuItem("Remove from favourites")) {
            favs.erase(favs.begin() + fav);
            config_.launcherFavouritesSet = true;
            saveLauncher();
        }
        if (fav > 0 && ImGui::MenuItem("Move left")) {
            std::swap(favs[fav], favs[fav - 1]);
            saveLauncher();
        }
        if (fav + 1 < int(favs.size()) && ImGui::MenuItem("Move right")) {
            std::swap(favs[fav], favs[fav + 1]);
            saveLauncher();
        }
    } else if (ImGui::MenuItem("Add to favourites")) {
        favs.push_back(it.key);
        config_.launcherFavouritesSet = true;
        saveLauncher();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Open new window")) {
        launch(it, true, false);
        search_.selected = -2;  // closes the launcher
    }
    if (it.kind != LaunchKind::Game && !it.store && ImGui::MenuItem("Run as administrator")) {
        launch(it, true, true);
        search_.selected = -2;
    }
    if (!it.exe.empty() && !IsHostExe(it.exe) && ImGui::MenuItem("Open file location")) {
        StartApps::ShowFile(it);
        search_.selected = -2;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Hide from the launcher")) {
        config_.launcherHidden.push_back(it.key);
        if (fav >= 0) favs.erase(favs.begin() + fav);
        saveLauncher();
        launchBuilt_ = -1e9;
    }
    ImGui::EndPopup();
}

void App::launcherRow(const LaunchItem& it, int index, float width, const std::vector<std::string>& favs) {
    const Palette& p = Colours();
    ImGui::PushID(index);
    float icon = std::round(24 * scale_), pad = 10 * scale_;
    float h = std::round(36 * scale_);
    ImVec2 at = ImGui::GetCursorScreenPos();
    bool sel = search_.selected == index;
    ImGui::PushStyleColor(ImGuiCol_Header, p.hover);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, p.hover);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, blend(p.hover, p.accent, 0.25f));
    if (ImGui::Selectable("##row", sel, ImGuiSelectableFlags_None, ImVec2(width, h))) {
        bool shift = ImGui::GetIO().KeyShift;
        launch(it, shift, false);
        search_.selected = -2;
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0 || ImGui::GetIO().MouseDelta.y != 0))
        search_.selected = index;
    if (sel && search_.scroll) {
        ImGui::SetScrollHereY(0.5f);
        search_.scroll = false;
    }
    int fav = -1;
    for (size_t i = 0; i < favs.size(); i++)
        if (ItemNamed(it, favs[i])) fav = int(i);
    launcherMenu(it, fav);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    float cy = at.y + h / 2;
    ImVec2 ic(at.x + pad, std::round(cy - icon / 2));
    if (const Texture* t = launchIcon(it)) {
        dl->AddImage((ImTextureID)(intptr_t)t->srv, ic, ImVec2(ic.x + icon, ic.y + icon));
    } else {
        dl->AddRectFilled(ic, ImVec2(ic.x + icon, ic.y + icon), col(blend(p.card, p.muted, 0.25f)), 4 * scale_);
    }
    // On the right: a star for a favourite, what a game is from, and a dot
    // while it's running.
    float right = at.x + width - pad;
    if (launchWindow(it)) {
        dl->AddCircleFilled(ImVec2(right - 3 * scale_, cy), 3.5f * scale_, col(p.good));
        right -= 14 * scale_;
    }
    ImGui::PushFont(fonts_.caption);
    std::string note;
    if (it.kind == LaunchKind::Game) {
        auto g = launchGames_.find(it.key);
        bool store = g != launchGames_.end() && g->second.store != GameStore::Local;
        note = store ? std::string(GameStoreName(g->second.store)) : "Game";
    }
    if (!note.empty()) {
        float nw = ImGui::CalcTextSize(note.c_str()).x;
        dl->AddText(ImVec2(right - nw, std::round(cy - ImGui::GetTextLineHeight() / 2)), col(p.muted), note.c_str());
        right -= nw + 10 * scale_;
    }
    if (fav >= 0) {
        float sw = ImGui::CalcTextSize(icon::Star).x;
        dl->AddText(ImVec2(right - sw, std::round(cy - ImGui::GetTextLineHeight() / 2)), col(blend(p.muted, p.warn, 0.6f)),
                    icon::Star);
        right -= sw + 10 * scale_;
    }
    ImGui::PopFont();
    float tx = ic.x + icon + pad;
    std::string name = clip(it.name, right - tx);
    dl->AddText(ImVec2(tx, std::round(cy - ImGui::GetTextLineHeight() / 2)), col(p.text), name.c_str());
    ImGui::PopID();
}

void App::launcherTile(const LaunchItem& it, int index, int fav, float w, float h) {
    const Palette& p = Colours();
    ImGui::PushID(1000000 + index);
    ImVec2 at = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##tile", ImVec2(w, h));
    bool hovered = ImGui::IsItemHovered();
    if (hovered && (ImGui::GetIO().MouseDelta.x != 0 || ImGui::GetIO().MouseDelta.y != 0)) search_.selected = index;
    if (clicked) {
        launch(it, ImGui::GetIO().KeyShift, false);
        search_.selected = -2;
    }
    if (search_.selected == index && search_.scroll) {
        ImGui::SetScrollHereY(0.5f);
        search_.scroll = false;
    }
    // Drag one onto another to put it there.
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
        ImGui::SetDragDropPayload("ks-fav", &fav, sizeof(fav));
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("ks-fav")) {
            int from = *static_cast<const int*>(pl->Data);
            auto& favs = config_.launcherFavourites;
            if (from >= 0 && from < int(favs.size()) && from != fav) {
                std::string k = favs[from];
                favs.erase(favs.begin() + from);
                favs.insert(favs.begin() + fav, k);
                saveLauncher();
            }
        }
        ImGui::EndDragDropTarget();
    }
    launcherMenu(it, fav);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool lit = search_.selected == index || ImGui::IsItemActive();
    if (lit || hovered) dl->AddRectFilled(at, ImVec2(at.x + w, at.y + h), col(p.hover), 6 * scale_);
    float icon = std::round(40 * scale_);
    ImVec2 ic(std::round(at.x + (w - icon) / 2), std::round(at.y + 10 * scale_));
    if (const Texture* t = launchIcon(it)) {
        dl->AddImage((ImTextureID)(intptr_t)t->srv, ic, ImVec2(ic.x + icon, ic.y + icon));
    } else {
        dl->AddRectFilled(ic, ImVec2(ic.x + icon, ic.y + icon), col(blend(p.card, p.muted, 0.25f)), 6 * scale_);
    }
    if (launchWindow(it))
        dl->AddCircleFilled(ImVec2(at.x + w / 2, ic.y + icon + 5 * scale_), 2.5f * scale_, col(p.good));
    ImGui::PushFont(fonts_.caption);
    std::string name = clip(it.name, w - 8 * scale_);
    float nw = ImGui::CalcTextSize(name.c_str()).x;
    dl->AddText(ImVec2(std::round(at.x + (w - nw) / 2), std::round(ic.y + icon + 10 * scale_)), col(p.text), name.c_str());
    ImGui::PopFont();
    ImGui::PopID();
}

bool App::LauncherFrame() {
    const Palette& p = Colours();
    ImGuiIO& io = ImGui::GetIO();
    takeLaunchSeed();
    buildLaunchItems();
    openWindows_ = windows_->List();
    search_.frames++;
    int64_t t = unixNow();

    std::vector<double> scores(launchItems_.size());
    for (size_t i = 0; i < launchItems_.size(); i++) {
        const LaunchItem& it = launchItems_[i];
        const std::vector<int>* plays = nullptr;
        if (it.kind == LaunchKind::Game) {
            auto pd = config_.gamePlays.find(it.source);
            if (pd != config_.gamePlays.end()) plays = &pd->second;
        }
        scores[i] = UseScore(config_.launcherUse, it, t, plays);
    }

    // What's listed: the favourites as tiles and the rest as rows, or the
    // matches for the search.
    std::string query = search_.query;
    bool searching = query.find_first_not_of(' ') != std::string::npos;
    const auto& favKeys = config_.launcherFavourites;
    std::vector<int> tiles, tileFav, rows, mostUsed;
    if (!searching) {
        for (size_t f = 0; f < favKeys.size(); f++)
            for (size_t i = 0; i < launchItems_.size(); i++)
                if (ItemNamed(launchItems_[i], favKeys[f])) {
                    tiles.push_back(int(i));
                    tileFav.push_back(int(f));
                    break;
                }
        std::vector<int> byUse;
        for (size_t i = 0; i < launchItems_.size(); i++)
            if (scores[i] >= 0.05 && std::find(tiles.begin(), tiles.end(), int(i)) == tiles.end()) byUse.push_back(int(i));
        std::stable_sort(byUse.begin(), byUse.end(), [&](int a, int b) { return scores[a] > scores[b]; });
        if (byUse.size() > size_t(kMostUsed)) byUse.resize(kMostUsed);
        mostUsed = byUse;
        rows = mostUsed;
        for (size_t i = 0; i < launchItems_.size(); i++) rows.push_back(int(i));
    } else {
        // Among equal matches, favourites first, then what's running:
        // Windows' counts miss whatever was opened from here or the taskbar.
        std::vector<double> rank = scores;
        for (size_t i = 0; i < launchItems_.size(); i++) {
            for (const auto& f : favKeys)
                if (ItemNamed(launchItems_[i], f)) rank[i] += 3;
            if (launchWindow(launchItems_[i])) rank[i] += 0.5;
        }
        for (size_t i : RankLaunchItems(launchItems_, rank, query)) {
            rows.push_back(int(i));
            if (rows.size() >= size_t(kMaxResults)) break;
        }
    }
    int count = int(tiles.size() + rows.size());
    auto itemAt = [&](int sel) -> const LaunchItem* {
        if (sel < 0 || sel >= count) return nullptr;
        return &launchItems_[sel < int(tiles.size()) ? tiles[sel] : rows[sel - tiles.size()]];
    };

    // Keys: the search box keeps them, so they're read whoever owns them.
    bool menuOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    bool keep = true;
    if (!menuOpen && search_.frames > 1) {
        int nt = int(tiles.size());
        int& s = search_.selected;
        if (searching && s < 0 && count > 0) s = 0;
        if (once(ImGuiKey_Escape)) keep = false;
        if (pressed(ImGuiKey_DownArrow)) {
            if (s < 0) s = 0;
            else if (s < nt) s = s + kTileColumns < nt ? s + kTileColumns : nt;
            else s = std::min(count - 1, s + 1);
            search_.scroll = true;
        }
        if (pressed(ImGuiKey_UpArrow)) {
            if (s > nt) s--;                                                    // up the rows
            else if (s == nt && nt > 0) s = (nt - 1) / kTileColumns * kTileColumns;  // into the tiles' last row
            else if (s >= kTileColumns && s < nt) s -= kTileColumns;           // up the tiles
            search_.scroll = true;
        }
        if (pressed(ImGuiKey_PageDown)) s = std::min(count - 1, std::max(s, nt) + 8), search_.scroll = true;
        if (pressed(ImGuiKey_PageUp)) s = std::max(searching ? 0 : nt, s - 8), search_.scroll = true;
        if (!searching && s >= 0 && s < nt) {
            if (pressed(ImGuiKey_RightArrow) && s + 1 < nt) s++;
            if (pressed(ImGuiKey_LeftArrow) && s > 0) s--;
        }
        if (s >= count) s = count - 1;
        if (once(ImGuiKey_Enter) || once(ImGuiKey_KeypadEnter)) {
            if (const LaunchItem* it = itemAt(s)) {
                launch(*it, io.KeyShift, io.KeyShift && io.KeyCtrl);
                keep = false;
            }
        }
    }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    float pad = std::round(16 * scale_);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, p.bg);
    ImGui::Begin("##launcher", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    float width = ImGui::GetContentRegionAvail().x;

    // The search box: a magnifier, then the text, in a large font.
    ImGui::PushFont(fonts_.heading);
    float boxH = std::round(ImGui::GetTextLineHeight() + 20 * scale_);
    ImVec2 boxMin = ImGui::GetCursorScreenPos(), boxMax(boxMin.x + width, boxMin.y + boxH);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(boxMin, boxMax, col(p.card), 8 * scale_);
    ImGui::PopFont();
    ImGui::PushFont(fonts_.body);
    float gw = ImGui::CalcTextSize(icon::Search).x;
    dl->AddText(ImVec2(boxMin.x + 14 * scale_, std::round(boxMin.y + (boxH - ImGui::GetTextLineHeight()) / 2)),
                col(p.muted), icon::Search);
    ImGui::PopFont();
    ImGui::PushFont(fonts_.heading);
    float textX = 14 * scale_ + gw + 12 * scale_;
    ImGui::SetCursorScreenPos(ImVec2(boxMin.x + textX, std::round(boxMin.y + (boxH - ImGui::GetFrameHeight()) / 2)));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
    ImGui::SetNextItemWidth(width - textX - 10 * scale_);
    bool wantFocus = search_.focus || (!menuOpen && !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                                       !ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGui::IsDragDropActive() &&
                                       ImGui::GetActiveID() == 0);
    if (wantFocus && !menuOpen) ImGui::SetKeyboardFocusHere();
    std::string before = search_.query;
    ImGui::InputTextWithHint("##search", "Search apps", search_.query, sizeof(search_.query));
    if (before != search_.query) {
        search_.selected = search_.query[0] ? 0 : -1;
        search_.scroll = true;
    }
    search_.focus = false;
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(boxMin.x, boxMax.y + 12 * scale_));

    // The list, scrolled under the search box, with a line of hints below.
    ImGui::PushFont(fonts_.caption);
    float footH = ImGui::GetTextLineHeightWithSpacing() + 6 * scale_;
    ImGui::PopFont();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, std::round(8 * scale_));
    ImGui::BeginChild("##list", ImVec2(width, ImGui::GetContentRegionAvail().y - footH), ImGuiChildFlags_None);
    float lw = ImGui::GetContentRegionAvail().x;
    auto heading = [&](const char* s) {
        ImGui::PushFont(fonts_.caption);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10 * scale_);
        ImGui::TextColored(p.muted, "%s", s);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 2 * scale_));
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    if (!searching) {
        if (!tiles.empty()) {
            heading("Favourites");
            float tw = std::floor(lw / kTileColumns), th = std::round(84 * scale_);
            for (size_t i = 0; i < tiles.size(); i++) {
                if (i % kTileColumns) ImGui::SameLine(0, 0);
                launcherTile(launchItems_[tiles[i]], int(i), tileFav[i], tw, th);
            }
            ImGui::Dummy(ImVec2(0, 10 * scale_));
        }
        int base = int(tiles.size());
        if (!mostUsed.empty()) {
            heading("Most used");
            for (size_t r = 0; r < mostUsed.size(); r++) launcherRow(launchItems_[rows[r]], base + int(r), lw, favKeys);
            ImGui::Dummy(ImVec2(0, 10 * scale_));
        }
        heading("All apps");
        // Only the rows in view are drawn: there are hundreds.
        ImGuiListClipper clip;
        int first = int(mostUsed.size());
        clip.Begin(int(rows.size()) - first, std::round(36 * scale_));
        int sel = search_.selected - base - first;
        if (search_.scroll && sel >= 0) clip.IncludeItemByIndex(sel);
        while (clip.Step())
            for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++)
                launcherRow(launchItems_[rows[first + r]], base + first + r, lw, favKeys);
    } else if (rows.empty()) {
        ImGui::Dummy(ImVec2(0, 12 * scale_));
        ImGui::SetCursorPosX(10 * scale_);
        ImGui::TextColored(p.muted, "No apps match \"%s\"", query.c_str());
    } else {
        for (size_t r = 0; r < rows.size(); r++) launcherRow(launchItems_[rows[r]], int(r), lw, favKeys);
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::PushFont(fonts_.caption);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6 * scale_);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10 * scale_);
    ImGui::TextColored(p.muted, "Enter opens  \xC2\xB7  Shift+Enter a new window  \xC2\xB7  Ctrl+Shift+Enter as administrator  \xC2\xB7  right-click for more");
    ImGui::PopFont();

    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    if (search_.selected == -2) keep = false;
    return keep;
}

}  // namespace ks
