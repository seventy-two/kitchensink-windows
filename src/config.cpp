#include "config.h"

#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#include <shlobj.h>
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <climits>
#endif

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "net.h"

namespace ks {

namespace {

#ifdef _WIN32
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValue = L"kitchensink";

std::wstring configPath(bool create) {
    PWSTR appData = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) return {};
    std::wstring dir = std::wstring(appData) + L"\\kitchensink";
    CoTaskMemFree(appData);
    if (create) CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\config.json";
}

std::string protect(const std::string& plain) {
    DATA_BLOB in{DWORD(plain.size()), (BYTE*)plain.data()}, out{};
    if (!CryptProtectData(&in, L"kitchensink token", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    DWORD n = 0;
    CryptBinaryToStringA(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &n);
    std::string b64(n, '\0');
    CryptBinaryToStringA(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, b64.data(), &n);
    b64.resize(n);
    LocalFree(out.pbData);
    return b64;
}

std::string unprotect(const std::string& b64) {
    DWORD n = 0;
    if (!CryptStringToBinaryA(b64.c_str(), DWORD(b64.size()), CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr))
        return {};
    std::string raw(n, '\0');
    CryptStringToBinaryA(b64.c_str(), DWORD(b64.size()), CRYPT_STRING_BASE64, (BYTE*)raw.data(), &n, nullptr, nullptr);
    DATA_BLOB in{n, (BYTE*)raw.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string plain((char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    return plain;
}

#else

// On Linux the settings are in $XDG_CONFIG_HOME/kitchensink (usually
// ~/.config/kitchensink), readable by this user only. There's no DPAPI, so
// the token is kept as it is, protected by the file's permissions.
std::string configDir() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return std::string(xdg);
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.config";
}

std::string configPath(bool create) {
    std::string dir = configDir() + "/kitchensink";
    if (create) {
        mkdir(configDir().c_str(), 0700);
        mkdir(dir.c_str(), 0700);
    }
    return dir + "/config.json";
}

std::string protect(const std::string& plain) { return plain; }
std::string unprotect(const std::string& stored) { return stored; }

std::string autostartPath() { return configDir() + "/autostart/kitchensink.desktop"; }

#endif

const char* priorityName(Priority p) {
    switch (p) {
    case Priority::Low: return "low";
    case Priority::High: return "high";
    default: return "normal";
    }
}

}  // namespace

Config LoadConfig() {
    Config c;
    std::ifstream f(configPath(false), std::ios::binary);
    if (!f) return c;
    std::stringstream ss;
    ss << f.rdbuf();
    auto j = nlohmann::json::parse(ss.str(), nullptr, false);
    if (!j.is_object()) return c;
    c.url = j.value("url", "");
    c.token = unprotect(j.value("token", ""));
    c.minPriority = ParsePriority(j.value("minPriority", "normal"));
    c.notify = j.value("notify", true);
    // "oled" was once one switch for all of OLED care.
    if (auto it = j.find("oled"); it != j.end() && it->is_boolean()) {
        bool on = it->get<bool>();
        c.oled = {on, on, on, on};
    } else if (it != j.end() && it->is_object()) {
        c.oled = {it->value("shift", false), it->value("black", false), it->value("dim", false), it->value("swap", false)};
    }
    c.hidePrivate = j.value("hidePrivate", false);
    c.cat = j.value("cat", false);
    c.place = j.value("place", "");
    c.theme = j.value("theme", "");
    if (auto it = j.find("cleared"); it != j.end() && it->is_object()) {
        c.cleared.through = it->value("through", int64_t(0));
        if (auto ids = it->find("ids"); ids != it->end() && ids->is_array())
            for (const auto& id : *ids)
                if (id.is_number_integer()) c.cleared.ids.insert(id.get<int64_t>());
    }
    auto ids = [&](const char* key, std::set<std::string>& out) {
        if (auto it = j.find(key); it != j.end() && it->is_array())
            for (const auto& id : *it)
                if (id.is_string()) out.insert(id.get<std::string>());
    };
    // strings reads a JSON array of strings (anything else in it skipped).
    auto strings = [](const nlohmann::json& in, const char* key) {
        std::vector<std::string> out;
        if (auto it = in.find(key); it != in.end() && it->is_array())
            for (const auto& v : *it)
                if (v.is_string()) out.push_back(v.get<std::string>());
        return out;
    };
    ids("expanded", c.expanded);
    ids("collapsed", c.collapsed);
    c.order = strings(j, "order");
    c.apps = strings(j, "apps");
    c.privateApps = strings(j, "privateApps");
    c.hideApps = j.value("hideApps", false);
    c.hiddenGames = strings(j, "hiddenGames");
    c.gameFolders = strings(j, "gameFolders");
    c.gameShortcuts = strings(j, "gameShortcuts");
    c.forceDim = j.value("forceDim", false);
    c.layout = j.value("layout", "");
    c.relevance = j.value("relevance", true);
    c.pins = strings(j, "pins");
    c.trayCollapsed = j.value("trayCollapsed", false);
    c.netExpanded = j.value("netExpanded", false);
    c.barPins = strings(j, "barPins");
    if (auto it = j.find("appGroups"); it != j.end() && it->is_array())
        for (const auto& g : *it) {
            if (!g.is_object()) continue;
            MenuGroup group;
            group.name = g.value("name", "");
            group.apps = strings(g, "apps");
            if (!group.name.empty()) c.appGroups.push_back(std::move(group));
        }
    c.hideTaskbar = j.value("hideTaskbar", false);
    c.taskbarAutoHide = j.value("taskbarAutoHide", false);
    c.launcherWinKey = j.value("launcherWinKey", true);
    c.launcherFavourites = strings(j, "launcherFavourites");
    c.launcherFavouritesSet = j.contains("launcherFavourites");
    c.launcherHidden = strings(j, "launcherHidden");
    c.launcherSeeded = j.value("launcherSeeded", false);
    if (auto it = j.find("launcherUse"); it != j.end() && it->is_object())
        for (const auto& [key, v] : it->items())
            if (v.is_array() && v.size() == 2 && v[0].is_number() && v[1].is_number_integer())
                c.launcherUse[key] = Use{v[0].get<double>(), v[1].get<int64_t>()};
    if (auto it = j.find("launcherPicks"); it != j.end() && it->is_object())
        for (const auto& [q, v] : it->items())
            if (v.is_string()) c.launcherPicks[q] = v.get<std::string>();
    if (auto it = j.find("gameNames"); it != j.end() && it->is_object())
        for (const auto& [found, v] : it->items())
            if (v.is_string()) c.gameNames[found] = v.get<std::string>();
    if (auto it = j.find("gamePlays"); it != j.end() && it->is_object())
        for (const auto& [found, v] : it->items())
            if (v.is_array())
                for (const auto& d : v)
                    if (d.is_number_integer()) c.gamePlays[found].push_back(d.get<int>());
    if (auto it = j.find("rowStyle"); it != j.end() && it->is_object())
        for (const auto& [id, v] : it->items())
            if (v.is_string()) c.rowStyle[id] = v.get<std::string>();
    if (auto it = j.find("news"); it != j.end() && it->is_object())
        for (const auto& [id, n] : it->items()) {
            if (!n.is_object()) continue;
            News v;
            // Kept as a string: JSON numbers can't hold all 64 bits.
            v.fingerprint = std::strtoull(n.value("fingerprint", "0").c_str(), nullptr, 16);
            v.changed = n.value("changed", int64_t(0));
            v.event = n.value("event", int64_t(0));
            c.news[id] = v;
        }
    return c;
}

bool SaveConfig(const Config& c) {
    nlohmann::json groups = nlohmann::json::array();
    for (const auto& g : c.appGroups) groups.push_back({{"name", g.name}, {"apps", g.apps}});
    nlohmann::json j = {
        {"url", c.url},
        {"token", protect(c.token)},
        {"minPriority", priorityName(c.minPriority)},
        {"notify", c.notify},
        {"oled", {{"shift", c.oled.shift}, {"black", c.oled.black}, {"dim", c.oled.dim}, {"swap", c.oled.swap}}},
        {"hidePrivate", c.hidePrivate},
        {"cat", c.cat},
        {"place", c.place},
        {"theme", c.theme},
        {"cleared", {{"through", c.cleared.through}, {"ids", c.cleared.ids}}},
        {"expanded", c.expanded},
        {"collapsed", c.collapsed},
        {"order", c.order},
        {"apps", c.apps},
        {"privateApps", c.privateApps},
        {"hideApps", c.hideApps},
        {"hiddenGames", c.hiddenGames},
        {"gameFolders", c.gameFolders},
        {"gameShortcuts", c.gameShortcuts},
        {"forceDim", c.forceDim},
        {"layout", c.layout},
        {"relevance", c.relevance},
        {"rowStyle", c.rowStyle},
        {"gameNames", c.gameNames},
        {"gamePlays", c.gamePlays},
        {"pins", c.pins},
        {"trayCollapsed", c.trayCollapsed},
        {"netExpanded", c.netExpanded},
        {"barPins", c.barPins},
        {"appGroups", groups},
        {"hideTaskbar", c.hideTaskbar},
        {"taskbarAutoHide", c.taskbarAutoHide},
        {"launcherWinKey", c.launcherWinKey},
        {"launcherHidden", c.launcherHidden},
        {"launcherSeeded", c.launcherSeeded},
    };
    // Only once set, so the first launch can take them from the pins.
    if (c.launcherFavouritesSet || !c.launcherFavourites.empty()) j["launcherFavourites"] = c.launcherFavourites;
    nlohmann::json uses = nlohmann::json::object();
    for (const auto& [key, u] : c.launcherUse) {
        // Two decimals are plenty, and keep the file readable.
        uses[key] = {std::round(u.score * 100) / 100, u.when};
    }
    j["launcherUse"] = uses;
    j["launcherPicks"] = c.launcherPicks;
    nlohmann::json news = nlohmann::json::object();
    for (const auto& [id, n] : c.news) {
        char fp[17];
        std::snprintf(fp, sizeof(fp), "%016llx", (unsigned long long)n.fingerprint);
        news[id] = {{"fingerprint", fp}, {"changed", n.changed}, {"event", n.event}};
    }
    j["news"] = news;
#ifdef _WIN32
    std::wstring path = configPath(true);
    std::wstring tmp = path + L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << j.dump(2);
        if (!f) return false;
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    std::string path = configPath(true);
    std::string tmp = path + ".tmp";
    // Created readable by this user only, as it holds the token.
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    std::string text = j.dump(2);
    bool ok = write(fd, text.data(), text.size()) == ssize_t(text.size());
    ok = fsync(fd) == 0 && ok;
    close(fd);
    return ok && rename(tmp.c_str(), path.c_str()) == 0;
#endif
}

#ifdef _WIN32

bool StartsWithWindows() {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    bool on = RegQueryValueExW(key, kRunValue, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(key);
    return on;
}

void SetStartWithWindows(bool on) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\"";
        RegSetValueExW(key, kRunValue, 0, REG_SZ, (const BYTE*)cmd.c_str(), DWORD((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, kRunValue);
    }
    RegCloseKey(key);
}

#else

bool StartsWithWindows() { return access(autostartPath().c_str(), F_OK) == 0; }

void SetStartWithWindows(bool on) {
    std::string path = autostartPath();
    if (!on) {
        unlink(path.c_str());
        return;
    }
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) return;
    exe[n] = 0;
    mkdir(configDir().c_str(), 0700);
    mkdir((configDir() + "/autostart").c_str(), 0755);
    std::ofstream f(path, std::ios::trunc);
    f << "[Desktop Entry]\nType=Application\nName=kitchensink\nExec=\"" << exe
      << "\" --minimised\nIcon=kitchensink\nX-GNOME-Autostart-enabled=true\n";
}

#endif

}  // namespace ks
