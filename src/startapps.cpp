#include "startapps.h"

#include <windows.h>
#include <knownfolders.h>
#include <propkey.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <chrono>

#include "images.h"
#include "net.h"
#include "winicon.h"
#include "winutil.h"

using Microsoft::WRL::ComPtr;

namespace ks {

namespace {

double seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// knownPath turns a path that starts with a known folder's GUID
// ("{6D809377-6AF0-444B-8957-A3773F02200E}\Mozilla Firefox\firefox.exe", as
// Start and UserAssist write them) into a real one; others are returned
// as they are.
std::wstring knownPath(const std::wstring& p) {
    if (p.size() < 39 || p[0] != L'{' || p[37] != L'}') return p;
    GUID id;
    if (FAILED(CLSIDFromString(p.substr(0, 38).c_str(), &id))) return p;
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &dir)) || !dir) return p;
    std::wstring out = std::wstring(dir) + p.substr(38);
    CoTaskMemFree(dir);
    return out;
}

// linkTarget is a shortcut's target, or empty.
std::wstring linkTarget(const std::wstring& lnk) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> persist;
    wchar_t target[MAX_PATH * 2] = L"";
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
        SUCCEEDED(link.As(&persist)) && SUCCEEDED(persist->Load(lnk.c_str(), STGM_READ)))
        link->GetPath(target, int(std::size(target)), nullptr, SLGP_RAWPATH);
    wchar_t expanded[MAX_PATH * 2] = L"";
    if (target[0] && ExpandEnvironmentStringsW(target, expanded, DWORD(std::size(expanded)))) return expanded;
    return target;
}

bool isExe(const std::wstring& p) { return p.size() > 4 && LowerPath(p.substr(p.size() - 4)) == L".exe"; }

std::wstring str(IShellItem2* item, REFPROPERTYKEY key) {
    PWSTR v = nullptr;
    std::wstring out;
    if (SUCCEEDED(item->GetString(key, &v)) && v) {
        out = v;
        CoTaskMemFree(v);
    }
    return out;
}

// scanAppsFolder lists Start's apps: the Apps folder holds every one, Store
// apps by their app ID and the Start menu's shortcuts by their target.
std::vector<LaunchItem> scanAppsFolder() {
    std::vector<LaunchItem> out;
    ComPtr<IShellItem> folder;
    ComPtr<IEnumShellItems> items;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))))
        return out;
    ComPtr<IShellItem> child;
    while (items->Next(1, &child, nullptr) == S_OK) {
        ComPtr<IShellItem2> item;
        if (FAILED(child.As(&item))) {
            child.Reset();
            continue;
        }
        PWSTR name = nullptr, parsing = nullptr;
        std::wstring n, p;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) n = name, CoTaskMemFree(name);
        if (SUCCEEDED(item->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &parsing)) && parsing)
            p = parsing, CoTaskMemFree(parsing);
        std::wstring target = str(item.Get(), PKEY_Link_TargetParsingPath);
        std::wstring args = str(item.Get(), PKEY_Link_Arguments);
        child.Reset();
        if (n.empty() || p.empty()) continue;
        // A browser opening a website is a web link, not an app.
        if (args.find(L"://") != std::wstring::npos) continue;
        if (!target.empty()) target = knownPath(target);
        std::string np = Narrow(p), nt = Narrow(target);
        if (!IsAppTarget(np, nt) || IsJunkName(Narrow(n)) || IsUninstaller(nt, Narrow(args))) continue;
        // A shortcut to a folder.
        if (!target.empty()) {
            DWORD attr = GetFileAttributesW(target.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
        }
        LaunchItem it;
        it.kind = LaunchKind::Shell;
        it.name = Narrow(n);
        it.appID = np;
        it.linkArgs = Narrow(args);
        it.key = "aumid:" + np;
        it.open = "shell:AppsFolder\\" + np;
        bool path = p.find(L'\\') != std::wstring::npos;
        if (!path && p.find(L'!') != std::wstring::npos) {
            it.store = true;
            it.family = Narrow(p.substr(0, p.find(L'!')));
        }
        std::wstring exe = isExe(target) ? target : (path && isExe(knownPath(p)) ? knownPath(p) : L"");
        if (!exe.empty()) {
            it.exe = Narrow(LowerPath(exe));
            if (!IsHostExe(it.exe)) it.aliases.push_back("exe:" + it.exe);
            // Squirrel apps (Discord, Slack's old installer) start through
            // their Update.exe: the app's windows are from the folder's
            // app-<version> exes.
            if (it.exe.size() > 11 && it.exe.compare(it.exe.size() - 11, 11, "\\update.exe") == 0)
                it.dir = it.exe.substr(0, it.exe.size() - 11);
        }
        it.iconFrom = it.store ? "appid:" + np : it.open;
        out.push_back(std::move(it));
    }
    return out;
}

// readUserAssist turns Windows' own run counts (UserAssist: programs and
// app IDs, and shortcuts) into starting scores for the launcher's order.
UseMap readUserAssist() {
    UseMap out;
    int64_t now = int64_t(time(nullptr));
    const wchar_t* keys[] = {
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\UserAssist\\{CEBFF5CD-ACE2-4F4F-9178-9926F41749EA}\\Count",
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\UserAssist\\{F4E57C4B-2036-49BC-B73E-8FA76CD28E8A}\\Count",
    };
    for (const wchar_t* k : keys) {
        HKEY h;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, k, 0, KEY_READ, &h) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; i++) {
            wchar_t name[1024];
            DWORD nameLen = DWORD(std::size(name)), type = 0;
            BYTE data[128];
            DWORD dataLen = sizeof(data);
            LONG r = RegEnumValueW(h, i, name, &nameLen, nullptr, &type, data, &dataLen);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (r != ERROR_SUCCESS || type != REG_BINARY) continue;
            int count = 0;
            int64_t focus = 0, last = 0;
            if (!UserAssistRun(std::string((const char*)data, dataLen), &count, &focus, &last)) continue;
            double score = SeedScore(count, focus, last, now);
            if (score < 0.01) continue;
            std::wstring n = Widen(Rot13(Narrow(name)));
            if (n.rfind(L"UEME_", 0) == 0) continue;
            std::wstring path = knownPath(n);
            std::string key;
            if (path.size() > 4 && LowerPath(path.substr(path.size() - 4)) == L".lnk") {
                std::wstring t = linkTarget(path);
                if (isExe(t)) key = "exe:" + Narrow(LowerPath(t));
            } else if (isExe(path) && path.find(L'\\') != std::wstring::npos) {
                key = "exe:" + Narrow(LowerPath(path));
            } else if (n.find(L'\\') == std::wstring::npos) {
                key = "aumid:" + Narrow(n);  // an app ID
            }
            if (key.empty()) continue;
            Use& u = out[key];
            double have = Decayed(u, now);
            if (score > have) u = Use{score, now};
        }
        RegCloseKey(h);
    }
    return out;
}

}  // namespace

StartApps::~StartApps() {
    {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void StartApps::Scan(bool force) {
    std::lock_guard<std::mutex> l(mu_);
    double t = seconds();
    if (!force && t - scanned_ < 60) return;
    scanned_ = t;
    scanWanted_ = true;
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    cv_.notify_all();
}

std::vector<LaunchItem> StartApps::Items() {
    std::lock_guard<std::mutex> l(mu_);
    return items_;
}

void StartApps::Seed() {
    std::lock_guard<std::mutex> l(mu_);
    seedWanted_ = true;
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    cv_.notify_all();
}

bool StartApps::TakeSeed(UseMap& out) {
    std::lock_guard<std::mutex> l(mu_);
    if (!seedReady_) return false;
    seedReady_ = false;
    out = std::move(seed_);
    seed_.clear();
    return true;
}

const Texture* StartApps::Icon(const LaunchItem& item, ImageCache& images) {
    std::string key = "start-icon:" + item.key;
    if (!icons_.Holds(key)) {
        std::lock_guard<std::mutex> l(mu_);
        if (iconAsked_.insert(key).second) {
            iconQueue_.emplace_back(key, item.iconFrom);
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
            cv_.notify_all();
        }
        return nullptr;
    }
    return icons_.Get(key, images);
}

void StartApps::run() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // In the background: Start's apps, then a burst of icons, are no
    // hurry next to RuneLite.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_lock<std::mutex> l(mu_);
    while (!stop_) {
        cv_.wait(l, [this] { return stop_ || scanWanted_ || seedWanted_ || !iconQueue_.empty(); });
        if (stop_) break;
        if (scanWanted_) {
            scanWanted_ = false;
            l.unlock();
            std::vector<LaunchItem> items = scanAppsFolder();
            l.lock();
            // Only a real change bumps the generation (the list is merged
            // again then, and may move under the pointer).
            auto same = [](const std::vector<LaunchItem>& a, const std::vector<LaunchItem>& b) {
                if (a.size() != b.size()) return false;
                for (size_t i = 0; i < a.size(); i++)
                    if (a[i].key != b[i].key || a[i].name != b[i].name || a[i].exe != b[i].exe) return false;
                return true;
            };
            bool changed = generation_ == 0 || !same(items, items_);
            if (changed) {
                items_ = std::move(items);
                generation_++;
            }
            l.unlock();
            if (changed && wake_) wake_();
            l.lock();
            continue;
        }
        if (seedWanted_) {
            seedWanted_ = false;
            l.unlock();
            UseMap seed = readUserAssist();
            l.lock();
            seed_ = std::move(seed);
            seedReady_ = true;
            l.unlock();
            if (wake_) wake_();
            l.lock();
            continue;
        }
        auto [key, from] = iconQueue_.front();
        iconQueue_.pop_front();
        l.unlock();
        std::string png = from.rfind("appid:", 0) == 0 ? IconFromAppID(Widen(from.substr(6)), 64) : IconFromShell(Widen(from), 64);
        icons_.Put(key, std::move(png));
        // One wake for a batch, not each icon.
        l.lock();
        bool more = !iconQueue_.empty();
        l.unlock();
        if (!more && wake_) wake_();
        l.lock();
    }
    l.unlock();
    CoUninitialize();
}

namespace {

bool shellRun(const LaunchItem& item, bool admin) {
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.nShow = SW_SHOWNORMAL;
    std::wstring file = Widen(item.open), args = Widen(item.args), dir = Widen(item.workDir);
    // As administrator: "runas" on the program itself, unless it's one
    // that runs others by their arguments (mmc.exe), which Start's entry
    // knows.
    if (admin && !item.exe.empty() && !item.store && !IsHostExe(item.exe) && item.args.empty() && item.linkArgs.empty())
        file = Widen(item.exe);
    sei.lpVerb = admin ? L"runas" : nullptr;
    sei.lpFile = file.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
    return ShellExecuteExW(&sei) != FALSE;
}

}  // namespace

bool StartApps::Launch(const LaunchItem& item, bool admin, std::function<void(bool)> done) {
    AllowSetForegroundWindow(ASFW_ANY);
    if (!admin) return shellRun(item, false);
    // As administrator, the consent prompt waits on the user: not on the
    // dashboard's thread.
    std::thread([item, done] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool ok = shellRun(item, true);
        CoUninitialize();
        if (done) done(ok);
    }).detach();
    return true;
}

void StartApps::ShowFile(const LaunchItem& item) {
    if (item.exe.empty()) return;
    std::wstring exe = Widen(item.exe);
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHParseDisplayName(exe.c_str(), nullptr, &pidl, 0, nullptr)) && pidl) {
        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        CoTaskMemFree(pidl);
    }
}

}  // namespace ks
