// The launcher's portable part: what it lists (every installed app, from
// Start's own list, the apps menu, the pins and the games, without the
// documents, web links and uninstallers Start also holds), how a search
// matches, and how use is counted, most used first with older use fading.
// startapps.h is the Windows side.
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ks {

// Where a launcher item came from, most wanted last: when two are the same
// app, the later kind's is kept.
enum class LaunchKind { Shell, Pin, App, Game };

struct LaunchItem {
    // key names it in config.json ("exe:<path>", "aumid:<app ID>",
    // "game:<name found as>"); aliases are other items' keys it took in
    // when merged, which favourites and use may name it by too.
    std::string key;
    std::vector<std::string> aliases;
    std::string name;
    LaunchKind kind = LaunchKind::Shell;
    std::string open;     // what's started: a path, or shell:AppsFolder\<parsing name>
    std::string args, workDir;  // passed when it's started
    std::string linkArgs;       // a Start entry's shortcut's arguments (it's started by its entry)
    std::string exe;      // the program, lower case, if known
    std::string family;   // a Store app's package family
    std::string appID;    // its app user model ID (Start's parsing name), if it has one
    std::string dir;      // a game's folder, lower case: its exes are its own
    std::string iconFrom; // what its icon is taken from
    std::string source;   // for a game or an apps menu app: its name in that list
    bool store = false;   // a Store (packaged) app
    // Whether the program's windows are this item's: not for an entry that
    // runs a shared exe its own way (RuneLite (safe mode)), which always
    // starts anew. A folder's (dir) windows are its own too: a game's, or
    // an app started through its updater (Discord's Update.exe).
    bool ownsWindows = true;
};

// Lower is s in ASCII lower case.
std::string Lower(const std::string& s);
// IsAppTarget says whether something Start lists is an app: a Store app, or
// a program (exe, msc, cpl, bat, cmd, ClickOnce) rather than a document,
// folder or web link. target is the shortcut's target (may be empty),
// parsing its parsing name in the Apps folder.
bool IsAppTarget(const std::string& parsing, const std::string& target);
// IsJunkName says whether a Start entry's name marks it as no app to open:
// it starts "Uninstall" or "Visit", or ends in "Website", "Read me",
// "Licence", "Release notes", "Manual" and the like.
bool IsJunkName(const std::string& name);
// IsUninstaller says whether a shortcut runs an uninstaller: an
// unins*.exe or uninstall*.exe, or an /uninstall argument.
bool IsUninstaller(const std::string& target, const std::string& args);
// IsHostExe says whether an exe runs many entries, each by its arguments
// (mmc.exe for the consoles, explorer.exe, rundll32.exe), so it says
// nothing about which app an entry is.
bool IsHostExe(const std::string& exe);
// NormalName is a name for spotting the same app listed twice: lower case,
// letters and digits only (empty for a name with none, which matches
// nothing).
std::string NormalName(const std::string& name);

// MergeLaunchItems makes one list from items from every source: Start's
// items that are another source's app (the same program, package or name)
// are folded into it, keeping its key among the aliases; so are a game's
// own exes. Items whose key or alias is in hidden are left out. The rest
// keep Start's own duplicates apart (consoles that share mmc.exe, say).
// Sorted A-Z.
std::vector<LaunchItem> MergeLaunchItems(std::vector<LaunchItem> items, const std::set<std::string>& hidden);

// ItemNamed says whether an item goes by a key, its own or an alias.
bool ItemNamed(const LaunchItem& item, const std::string& key);

// MatchScore rates how well a search matches a name, 0 for not at all:
// the whole name (100), its start (80) or a word's (78), the words'
// initials ("vsc" for Visual Studio Code, 50), anywhere in it (40), or its
// letters in order (10). Case is ignored; words split at spaces, marks and
// a capital after a small letter (RuneLite).
int MatchScore(const std::string& name, const std::string& query);

// Use is how much an item has been used: a score that halves every
// kHalfLifeDays, as of when (Unix seconds).
struct Use {
    double score = 0;
    int64_t when = 0;
};
using UseMap = std::map<std::string, Use>;
constexpr double kHalfLifeDays = 14;
// Decayed is the score as of now.
double Decayed(const Use& u, int64_t now);
// AddUse adds amount to the item's score as of now.
void AddUse(UseMap& uses, const std::string& key, double amount, int64_t now);
// UseScore is an item's score as of now, across its key and aliases, plus
// a game's play days (one each, fading in the same way).
double UseScore(const UseMap& uses, const LaunchItem& item, int64_t now, const std::vector<int>* playDays = nullptr);
// PruneUses drops scores faded below a hundredth.
void PruneUses(UseMap& uses, int64_t now);

// Rot13 decodes UserAssist's value names (letters only are turned).
std::string Rot13(const std::string& s);
// UserAssistRun reads a UserAssist value's data (Windows 7 and later, 72
// bytes): how often it was run, at 4; how long it had the focus, in
// milliseconds, at 12; and when last, a FILETIME at 60, returned in Unix
// seconds (0 for never). It's false for data too short.
bool UserAssistRun(const std::string& data, int* count, int64_t* focusMs, int64_t* lastRun);
// SeedScore is the starting score for an app Windows saw run count times,
// in front for focusMs, last at lastRun: a launcher launch is worth 1, so
// many runs (or hours in use) count for a few, faded since the last.
double SeedScore(int count, int64_t focusMs, int64_t lastRun, int64_t now);

// UseBonus turns a use score into points added to a match (at most 20):
// enough for a much-used app to pass a better match of one never used,
// not enough to pass a much better one.
double UseBonus(double score);
// NormalQuery is a search as kept for remembering picks: lower case,
// spaces trimmed and single.
std::string NormalQuery(const std::string& query);
// RankLaunchItems orders items for a search, best match (plus each item's
// bonus) first, then the biggest bonus, then A-Z; items that don't match
// are dropped. With an empty query, all of them by bonus then A-Z.
std::vector<size_t> RankLaunchItems(const std::vector<LaunchItem>& items, const std::vector<double>& bonus,
                                    const std::string& query);

}  // namespace ks
