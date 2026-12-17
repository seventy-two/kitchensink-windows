// The launcher's Windows side: the apps Start lists (its Apps folder, Store
// apps and all), read on a thread of its own with their icons, Windows'
// own count of how often each was run (UserAssist), to start the launcher's
// most-used order from, and starting them. Stubbed on Linux.
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "appindex.h"
#include "iconstore.h"

namespace ks {

class ImageCache;
struct Texture;

class StartApps {
public:
    StartApps() = default;
    ~StartApps();
    // SetWake gives what to call when a scan or an icon is ready.
    void SetWake(std::function<void()> wake) { wake_ = std::move(wake); }
    // Scan reads Start's apps again, unless it did within the last minute.
    void Scan(bool force = false);
    // Items is the last scan's apps (as LaunchKind::Shell), and Generation
    // a number that goes up each time they change.
    std::vector<LaunchItem> Items();
    unsigned Generation() const { return generation_; }
    // Seed reads Windows' run counts once, as scores by item key;
    // TakeSeed hands them over when they're ready.
    void Seed();
    bool TakeSeed(UseMap& out);
    // Icon is a Start app's icon, or null while it's being read.
    const Texture* Icon(const LaunchItem& item, ImageCache& images);
    // Launch starts an item (all but games), false if Windows couldn't.
    // As administrator it goes on a thread of its own (the consent prompt
    // waits), returning true, and done hears how it went.
    static bool Launch(const LaunchItem& item, bool admin, std::function<void(bool)> done = nullptr);
    // ShowFile opens the item's folder in File Explorer with it selected,
    // if it's a program on disk.
    static void ShowFile(const LaunchItem& item);

private:
    void run();
    std::function<void()> wake_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::thread thread_;
    bool stop_ = false, scanWanted_ = false, seedWanted_ = false, seedReady_ = false;
    double scanned_ = -1e9;
    std::vector<LaunchItem> items_;
    std::atomic<unsigned> generation_{0};
    UseMap seed_;
    std::deque<std::pair<std::string, std::string>> iconQueue_;  // key, what it's from
    std::set<std::string> iconAsked_;
    IconStore icons_;
};

}  // namespace ks
