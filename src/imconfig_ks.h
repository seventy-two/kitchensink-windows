// ImGui settings for kitchensink (IMGUI_USER_CONFIG): a failed ImGui check
// is written to %TEMP%\kitchensink-asserts.log (once per place) instead of
// stopping the app with a dialog, which would pop up over a game.
#pragma once

#include <cstdio>
#include <cstdlib>

inline void KsImAssertFailed(const char* expr, const char* file, int line) {
    static const char* lastFile = nullptr;
    static int lastLine = 0;
    if (file == lastFile && line == lastLine) return;
    lastFile = file, lastLine = line;
#ifdef _WIN32
    const char* dir = std::getenv("TEMP");
#else
    const char* dir = "/tmp";
#endif
    char path[512];
    std::snprintf(path, sizeof path, "%s/kitchensink-asserts.log", dir ? dir : ".");
    if (FILE* f = std::fopen(path, "a")) {
        std::fprintf(f, "%s:%d: %s\n", file, line, expr);
        std::fclose(f);
    }
}

#define IM_ASSERT(e) ((e) ? (void)0 : KsImAssertFailed(#e, __FILE__, __LINE__))
