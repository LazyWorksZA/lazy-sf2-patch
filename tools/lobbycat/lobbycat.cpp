// Build step: writes the lobby archive's screens (connect, host, join, briefing and its two popups: each a UTF-16 screen INI and its own .STR) into a folder,
// from the same layout and text table the mod embeds. tools/catx.py pack then packs the folder into LazySF2PatchLobby.cat.
#include <windows.h>

#include <cstdio>
#include <string>

#include "hooks/lobby_cat.h"
#include "hooks/lobby_splice.h"

namespace {

bool write_file(const std::wstring& path, const std::string& bytes) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    return std::fclose(f) == 0 && ok;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    using namespace LazyWorks::SF2Patch::hooks;
    if (argc != 2) {
        std::fputs("usage: lazysf2-lobbycat <out_dir>\n", stderr);
        return 2;
    }
    const std::wstring dir = std::wstring(argv[1]) + L"\\";
    const std::wstring layout = lobby_ini_prepare(lobby_ini_default());
    for (const CatScreen& c : kCatScreens) {
        std::wstring ini, why;
        if (!cat_screen_ini(layout, c, ini, &why)) {
            std::fwprintf(stderr, L"lobbycat: %ls: %ls\n", c.screen, why.c_str());
            return 1;
        }
        std::string str;
        if (!c.stock_ini && !screen_str(screen_keys(ini), str, &why)) {
            std::fwprintf(stderr, L"lobbycat: %ls text: %ls\n", c.screen, why.c_str());
            return 1;
        }
        std::string bytes = "\xff\xfe";
        bytes.append(reinterpret_cast<const char*>(ini.data()), ini.size() * sizeof(wchar_t));
        std::wstring str_file = c.text_file;
        str_file.replace(str_file.size() - 3, 3, L"STR");
        if (!write_file(dir + c.ini_file, bytes) || (!c.stock_ini && !write_file(dir + str_file, str))) {
            std::fputs("lobbycat: cannot write the output files\n", stderr);
            return 1;
        }
    }
    return 0;
}
