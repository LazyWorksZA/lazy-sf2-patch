# Changing the look of the multiplayer lobby

The lobby screens (connect, host, join, briefing and its two pop-ups) are described by one ini file. The mod has a copy built in. You can replace it with your own.

## How to

1. Copy `src/hooks/lobby/LazySF2Lobby.ini` from this repository (or use the copy from the release) to
   `Saved Games\ThirdWire\StrikeFighters2\Menu\LazySF2Lobby.ini`. Create the `Menu` folder if it is not there.
2. Change the file. Positions, styles, colours and text keys are yours to change.
3. Start the game. The mod reads the file each time the menus load, and writes a line to `lazysf2.log` that says which layout it used.

## Rules

- Your file replaces the built-in one as a whole. The mod does not merge the two.
- Keep every section name and every `MenuItemNNN=<name>` entry. The mod finds items by name, and the menu code uses them by their number. Items that come in a group (the seat rows, the column heads, the briefing's rows and tabs) must keep their order. Do not add or remove items.
- If an item is missing, or a group is out of order, the mod does not use your file. It logs why and uses the built-in layout.
- `%LAZYSF2_MENU_CODE%` stands for the path of the mod's menu code. The mod sets `MenuCodeDLL` in each of the six screens itself, so you can leave it as it is.
- Lines that start with `;` are comments and are dropped. Use plain text with CRLF or LF line ends (ASCII, UTF-8 or UTF-16 all work).
- Use section names exactly as in the built-in file, including the case.
- The file must stay under 100000 characters.
- The `[LazySF2LobbyLayout]` section, with the keys for the briefing's sizes, comes in a later version.

To go back to the built-in layout, delete your file.
