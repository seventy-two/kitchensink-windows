#include "appindex.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

namespace ks {

namespace {

bool endsWith(const std::string& s, const std::string& end) {
    return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

// extension is a path's extension, lower case without its dot, or empty.
std::string extension(const std::string& path) {
    size_t slash = path.find_last_of("\\/");
    size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    return Lower(path.substr(dot + 1));
}

// scheme is a URL's scheme, lower case ("https"), or empty: one letter
// before the colon is a drive.
std::string scheme(const std::string& s) {
    size_t colon = s.find(':');
    if (colon == std::string::npos || colon < 2) return "";
    for (size_t i = 0; i < colon; i++) {
        char c = s[i];
        if (!std::isalnum((unsigned char)c) && c != '+' && c != '-' && c != '.') return "";
    }
    return Lower(s.substr(0, colon));
}

bool isAlnum(char c) { return std::isalnum((unsigned char)c) != 0; }

}  // namespace

std::string Lower(const std::string& s) {
    std::string out = s;
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return out;
}

bool IsAppTarget(const std::string& parsing, const std::string& target) {
    static const std::set<std::string> programs = {"exe", "msc", "cpl", "bat", "cmd", "com", "appref-ms"};
    // Web links, and games' store links (the games come from the stores
    // themselves).
    for (const std::string& s : {parsing, target}) {
        std::string sc = scheme(s);
        if (!sc.empty()) return false;
    }
    // The help viewer only ever opens a document.
    if (Lower(target).size() >= 6 && endsWith(Lower(target), "\\hh.exe")) return false;
    if (!target.empty()) return programs.count(extension(target)) > 0;
    // No target: a Store app ("family!App"), an app ID a program gave
    // itself ("Microsoft.Office.WINWORD.EXE.15"), or a file by its path.
    bool path = parsing.find('\\') != std::string::npos || parsing.find('/') != std::string::npos;
    if (!path) return true;
    return programs.count(extension(parsing)) > 0;
}

bool IsJunkName(const std::string& name) {
    std::string n = Lower(name);
    static const char* junk[] = {"uninstall", "readme", "read me", "release notes", "documentation", "user guide",
                                 "user manual", "website", "web site", "on the web", "changelog", "change log",
                                 "licence", "license", "eula", "what's new", "visit ", "manuals", "module docs"};
    for (const char* j : junk)
        if (n.find(j) != std::string::npos) return true;
    return false;
}

bool IsHostExe(const std::string& exe) {
    static const char* hosts[] = {"mmc.exe", "explorer.exe", "rundll32.exe", "control.exe", "cmd.exe",
                                  "powershell.exe", "pwsh.exe", "wscript.exe", "cscript.exe", "javaw.exe",
                                  "java.exe", "msiexec.exe", "dllhost.exe", "conhost.exe", "py.exe",
                                  "pythonw.exe", "python.exe", "update.exe", "wt.exe"};
    size_t slash = exe.find_last_of("\\/");
    std::string file = Lower(slash == std::string::npos ? exe : exe.substr(slash + 1));
    for (const char* h : hosts)
        if (file == h) return true;
    return false;
}

std::string NormalName(const std::string& name) {
    std::string out;
    for (char c : Lower(name))
        if (isAlnum(c)) out += c;
    return out;
}

bool ItemNamed(const LaunchItem& item, const std::string& key) {
    if (item.key == key) return true;
    return std::find(item.aliases.begin(), item.aliases.end(), key) != item.aliases.end();
}

std::vector<LaunchItem> MergeLaunchItems(std::vector<LaunchItem> items, const std::set<std::string>& hidden) {
    // The most wanted kind first, then the order given.
    std::stable_sort(items.begin(), items.end(),
                     [](const LaunchItem& a, const LaunchItem& b) { return int(a.kind) > int(b.kind); });
    std::vector<LaunchItem> out;
    std::map<std::string, size_t> byExe, byFamily, byName, byKey;
    auto absorb = [&](size_t into, LaunchItem& from) {
        LaunchItem& it = out[into];
        if (from.key != it.key && !ItemNamed(it, from.key)) it.aliases.push_back(from.key);
        for (auto& a : from.aliases)
            if (!ItemNamed(it, a)) it.aliases.push_back(a);
        if (it.appID.empty()) it.appID = from.appID;
        if (it.exe.empty()) it.exe = from.exe;
        if (it.family.empty()) it.family = from.family;
    };
    auto index = [&](size_t i) {
        const LaunchItem& it = out[i];
        byKey.emplace(it.key, i);
        // Start's own entries keep their duplicates apart (two apps in one
        // package, two shortcuts to one exe); another source's app takes
        // in Start's for the same program, package or name.
        if (it.kind == LaunchKind::Shell) return;
        if (!it.exe.empty() && !IsHostExe(it.exe)) byExe.emplace(it.exe, i);
        if (!it.family.empty()) byFamily.emplace(Lower(it.family), i);
        byName.emplace(NormalName(it.name), i);
    };
    auto lookup = [](const std::map<std::string, size_t>& m, const std::string& k) -> long {
        auto it = m.find(k);
        return it == m.end() ? -1 : long(it->second);
    };
    // Start entries that share an exe are its different modes (Firefox and
    // Firefox Private Browsing): those go by name only.
    std::map<std::string, int> shellExes;
    for (const auto& item : items)
        if (item.kind == LaunchKind::Shell && !item.exe.empty()) shellExes[item.exe]++;
    for (auto& item : items) {
        if (item.key.empty() || item.name.empty()) continue;
        long into = lookup(byKey, item.key);
        bool byProgram = !item.exe.empty() && !IsHostExe(item.exe) &&
                         (item.kind != LaunchKind::Shell || shellExes[item.exe] == 1);
        if (into < 0 && byProgram) into = lookup(byExe, item.exe);
        if (into < 0 && !item.family.empty()) into = lookup(byFamily, Lower(item.family));
        if (into < 0) into = lookup(byName, NormalName(item.name));
        // A game's own exes (its launcher, say) are the game.
        if (into < 0 && !item.exe.empty())
            for (size_t i = 0; i < out.size() && into < 0; i++)
                if (out[i].kind == LaunchKind::Game && !out[i].dir.empty() &&
                    item.exe.compare(0, out[i].dir.size() + 1, out[i].dir + "\\") == 0)
                    into = long(i);
        if (into >= 0) {
            absorb(size_t(into), item);
            continue;
        }
        out.push_back(std::move(item));
        index(out.size() - 1);
    }
    out.erase(std::remove_if(out.begin(), out.end(),
                             [&](const LaunchItem& it) {
                                 if (hidden.count(it.key)) return true;
                                 for (const auto& a : it.aliases)
                                     if (hidden.count(a)) return true;
                                 return false;
                             }),
              out.end());
    std::stable_sort(out.begin(), out.end(), [](const LaunchItem& a, const LaunchItem& b) {
        std::string x = Lower(a.name), y = Lower(b.name);
        return x != y ? x < y : a.key < b.key;
    });
    return out;
}

int MatchScore(const std::string& name, const std::string& query) {
    std::string n = Lower(name), q;
    for (char c : Lower(query))
        if (c != ' ' || (!q.empty() && q.back() != ' ')) q += c;
    while (!q.empty() && q.back() == ' ') q.pop_back();
    if (q.empty()) return 1;
    if (n == q) return 100;
    if (n.compare(0, q.size(), q) == 0) return 80;
    // Where each word starts: after a space or mark, or at a capital
    // after a small letter.
    std::vector<size_t> starts;
    for (size_t i = 0; i < name.size(); i++) {
        bool start = i == 0 ? isAlnum(name[0])
                            : isAlnum(name[i]) && (!isAlnum(name[i - 1]) ||
                                                   (std::isupper((unsigned char)name[i]) &&
                                                    std::islower((unsigned char)name[i - 1])));
        if (start) starts.push_back(i);
    }
    for (size_t s : starts)
        if (n.compare(s, q.size(), q) == 0) return 60;
    std::string initials;
    for (size_t s : starts) initials += n[s];
    if (q.size() >= 2 && initials.compare(0, q.size(), q) == 0) return 50;
    if (n.find(q) != std::string::npos) return 40;
    size_t at = 0;
    for (char c : q) {
        if (c == ' ') continue;
        at = n.find(c, at);
        if (at == std::string::npos) return 0;
        at++;
    }
    return q.size() >= 2 ? 10 : 0;
}

double Decayed(const Use& u, int64_t now) {
    double days = double(now - u.when) / 86400.0;
    if (days < 0) days = 0;
    return u.score * std::pow(0.5, days / kHalfLifeDays);
}

void AddUse(UseMap& uses, const std::string& key, double amount, int64_t now) {
    Use& u = uses[key];
    u.score = Decayed(u, now) + amount;
    u.when = now;
}

double UseScore(const UseMap& uses, const LaunchItem& item, int64_t now, const std::vector<int>* playDays) {
    double s = 0;
    auto add = [&](const std::string& k) {
        auto it = uses.find(k);
        if (it != uses.end()) s += Decayed(it->second, now);
    };
    add(item.key);
    for (const auto& a : item.aliases) add(a);
    if (playDays)
        for (int d : *playDays) s += Decayed(Use{1, int64_t(d) * 86400 + 43200}, now);
    return s;
}

void PruneUses(UseMap& uses, int64_t now) {
    for (auto it = uses.begin(); it != uses.end();) it = Decayed(it->second, now) < 0.01 ? uses.erase(it) : std::next(it);
}

std::string Rot13(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') c = char('a' + (c - 'a' + 13) % 26);
        else if (c >= 'A' && c <= 'Z') c = char('A' + (c - 'A' + 13) % 26);
    }
    return out;
}

bool UserAssistRun(const std::string& data, int* count, int64_t* lastRun) {
    if (data.size() < 68) return false;
    auto u32 = [&](size_t at) {
        return uint32_t((unsigned char)data[at]) | uint32_t((unsigned char)data[at + 1]) << 8 |
               uint32_t((unsigned char)data[at + 2]) << 16 | uint32_t((unsigned char)data[at + 3]) << 24;
    };
    *count = int(u32(4));
    uint64_t ft = uint64_t(u32(60)) | uint64_t(u32(64)) << 32;
    // FILETIME counts 100 ns from 1601.
    constexpr uint64_t kEpoch = 116444736000000000ULL;
    *lastRun = ft > kEpoch ? int64_t((ft - kEpoch) / 10000000ULL) : 0;
    return true;
}

double SeedScore(int count, int64_t lastRun, int64_t now) {
    if (count <= 0 || lastRun <= 0) return 0;
    return Decayed(Use{std::log2(1.0 + count), lastRun}, now);
}

std::vector<size_t> RankLaunchItems(const std::vector<LaunchItem>& items, const std::vector<double>& scores,
                                    const std::string& query) {
    std::vector<size_t> out;
    std::vector<int> match(items.size(), 0);
    for (size_t i = 0; i < items.size(); i++) {
        int m = MatchScore(items[i].name, query);
        if (m == 0 && !items[i].exe.empty()) {
            // The program's own name ("cmd" for Command Prompt), a little
            // under the same match on the name.
            std::string file = items[i].exe.substr(items[i].exe.find_last_of("\\/") + 1);
            if (endsWith(file, ".exe")) file.resize(file.size() - 4);
            m = std::max(0, MatchScore(file, query) - 5);
            if (m < 40) m = 0;  // not for scattered letters
        }
        match[i] = m;
        if (m > 0) out.push_back(i);
    }
    std::stable_sort(out.begin(), out.end(), [&](size_t a, size_t b) {
        if (match[a] != match[b]) return match[a] > match[b];
        double sa = a < scores.size() ? scores[a] : 0, sb = b < scores.size() ? scores[b] : 0;
        return sa > sb;  // items come A-Z, which the stable sort keeps
    });
    return out;
}

}  // namespace ks
