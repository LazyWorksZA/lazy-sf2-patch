// Build step: writes the lobby archive's connect screen (NetworkConnectScreen.INI, UTF-16, and LazySF2PatchConnect.STR) into a folder,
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
    std::wstring ini, why;
    if (!connect_screen_ini(lobby_ini_prepare(lobby_ini_default()), ini, &why)) {
        std::fwprintf(stderr, L"lobbycat: connect screen: %ls\n", why.c_str());
        return 1;
    }
    std::string str;
    if (!connect_screen_str(connect_screen_keys(ini), str, &why)) {
        std::fwprintf(stderr, L"lobbycat: connect screen text: %ls\n", why.c_str());
        return 1;
    }
    std::string bytes = "\xff\xfe";
    bytes.append(reinterpret_cast<const char*>(ini.data()), ini.size() * sizeof(wchar_t));
    if (!write_file(dir + L"NetworkConnectScreen.INI", bytes) || !write_file(dir + L"LazySF2PatchConnect.STR", str)) {
        std::fputs("lobbycat: cannot write the output files\n", stderr);
        return 1;
    }
    return 0;
}
