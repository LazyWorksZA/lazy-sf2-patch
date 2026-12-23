# Changing the look of the multiplayer lobby

Two kinds of file control the lobby screens. `LazySF2Lobby.ini` sets only the sizes, positions and colours that the mod itself draws. A screen's own ini (and its text file) sets the screen's items. The mod has built-in copies of both. You can replace them with your own.

## Sizes, positions and colours: `LazySF2Lobby.ini`

The briefing's map and lists and the host's and pilot's lists are drawn by the mod, not by the game's menu system. `LazySF2Lobby.ini` holds the numbers for that drawing, in its `[LazySF2LobbyLayout]` section.

1. Copy `src/hooks/lobby/LazySF2Lobby.ini` from this repository to
   `Saved Games\ThirdWire\StrikeFighters2\Menu\LazySF2Lobby.ini`. Create the `Menu` folder if it is not there.
2. Change the numbers in `[LazySF2LobbyLayout]`. Lines that start with `;` are comments.
3. Start the game. The mod reads the file once per game start, when the lobby first needs it. It writes a line to `lazysf2.log`: `menu: lobby layout from the mod Menu folder` or `from the built-in default`.

Rules:

- Your file replaces the built-in one as a whole. The mod does not merge the two. A key that is missing or has a bad value takes its built-in value, and the log names it (`menu: lobby layout key ... missing or bad, default used`).
- Only the `[LazySF2LobbyLayout]` section is read. A file without it is not used: the log says why and the built-in layout stays.
- ASCII, UTF-8 and UTF-16 text work, with CRLF or LF line ends. The file must be under 1 MB.

## Items of a screen: the screen's own ini

The screens (their buttons, labels, fields and text keys) are in the archive `Menu\LazySF2PatchLobby.cat` of the game folder. To change what a screen holds, put that screen's own ini in the `Menu` folder of your mod (`Saved Games\ThirdWire\StrikeFighters2\Menu`). A loose file wins over the archive, because the game's file manager opens loose files before the archives it has mounted. Your file is the whole screen: the game does not merge it with the archive's. The same holds for a screen's text file.

To start from the built-in file, extract it from the archive with `tools/catx.py` into a folder outside this repository.

The archive holds these screens:

| Screen | Ini file | Text file |
|---|---|---|
| Connect | `NetworkConnectScreen.INI` | `LazySF2PatchConnect.STR` |
| Host | `LazyLobbyHostScreen.INI` | `LazySF2PatchHost.STR` |
| Join | `LazyLobbyJoinScreen.INI` | `LazySF2PatchJoin.STR` |
| Briefing (pilot) | `LazyLobbyBriefScreen.INI` | `LazySF2PatchBrief.STR` |
| Briefing (host, with Done) | `LazyLobbyBriefHostScreen.INI` | `LazySF2PatchBriefHost.STR` |
| Briefing pop-up: edit | `LazyLobbyBriefPopup.INI` | `LazySF2PatchBriefEdit.STR` |
| Briefing pop-up: changes | `LazyLobbyBriefChanges.INI` | `LazySF2PatchBriefChanges.STR` |
| Hangar | `LazyLobbyHangarScreen.INI` | `LazySF2PatchHangar.STR` |
| Host screen after Done | `LazyLobbyHostDoneScreen.INI` | `LazySF2PatchHostDone.STR` |
| Debrief (host) | `LazyLobbyDebriefHostScreen.INI` | `LazySF2PatchDebriefHost.STR` |
| Debrief (pilot) | `LazyLobbyDebriefJoinScreen.INI` | `LazySF2PatchDebriefJoin.STR` |
| Loadout | `LazyLobbyLoadoutScreen.INI` | the game's own `LoadoutScreen.str` |
| Single Mission (host) | `LazyLobbySingleMissionScreen.INI` | the game's own `SingleMissionScreen.str` |

Rules:

- Keep every `MenuItemNNN=<name>` entry in its place. The mod's menu code refers to the items by their numbers in the built-in file, so do not add, remove or reorder items. The position, style, colour and text key of an item are yours to change.
- Keep `MenuCodeDLL` and `TextFilename` as they are in the built-in file. Most screens run the mod's code (`..\Core\LazySF2PatchNet.dll`). The Hangar, Debrief, Loadout and Single Mission screens keep the game's own menu code.
- A screen's file sees only its own sections, so keep the `#include` lines at its end.

To go back to the built-in screen, delete your file.
