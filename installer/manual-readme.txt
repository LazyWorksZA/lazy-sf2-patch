Lazy SF2 Patch {version}: manual install
========================================

A fan-made mod for Strike Fighters 2 (July 2013 patch), not affiliated with
Third Wire Productions. You need your own copy of the game.

These are the mod's files for putting in the game folder yourself, without the
installer. On Windows 10 or later the installer (the .msi file on the release
page) is easier. It needs Windows 10 or later.

Windows 7 and 8: best effort. We do not test the mod there, so we cannot say
that it works. Please tell us whether it does:
https://github.com/LazyWorksZA/lazy-sf2-patch/issues


Install
-------
1. Close the game.
2. Open the game folder: the one that contains StrikeFighters2.exe.
3. Look for a winmm.dll there. If there is one and there is no
   lazysf2.manifest.txt, it belongs to another mod. Stop: do not extract this
   zip, not even without replacing files. Our lazysf2.manifest.txt would mark
   the other mod's file as ours. (Exception: you copied our own winmm.dll
   there by hand earlier. Then go on, and replace it.)
4. Extract everything in this zip into the game folder, so that winmm.dll is
   next to StrikeFighters2.exe. The zip also has files for the game's Core and
   Menu folders; keep those folders. Windows may ask for administrator rights.
5. Start the game as usual. Options > Graphics now shows Display Mode and
   Screen.

The mod's settings are in the game's Options.


Multiplayer
-----------
Multiplayer needs one line in the game's settings. The installer writes it for
you; with a manual install you do it yourself:

1. Close the game.
2. Open StrikeFighters2.ini in the game folder with Notepad. If the game is
   under Program Files, start Notepad with "Run as administrator" first, and
   open the file from there: otherwise Windows does not let you save it.
3. Find the line NetworkLayerDLL= under [System]. If it is empty, change it to:

   NetworkLayerDLL=LazySF2PatchNet

   If the line is missing, add it under [System]. If it names another DLL,
   another mod uses it: leave it as it is. Multiplayer of this mod is then off.
4. Save the file.

The main menu then shows Multiplayer. Without this line, everything else in the
mod works.


Tacview
-------
Turn on Tacview Recording in Options > Gameplay to record your flights. There is
also an add-on for Tacview, as a separate zip on the release page. INSTALL.md in
the project says where it goes.


Update
------
Close the game, and extract the new zip into the game folder. Replace the files
that are there.

You can also run the installer over a manual install. After that, remove the
mod from Installed apps in Windows.


Remove
------
1. Close the game.
2. Open StrikeFighters2.ini in the game folder with Notepad (as administrator,
   as above, if the game is under Program Files). If you see
   NetworkLayerDLL=LazySF2PatchNet, change it to NetworkLayerDLL= and save.
3. Open Options.ini in Saved Games\ThirdWire\StrikeFighters2 (in your user
   folder) with Notepad. If you see ExporterDLL=LazySF2PatchTacview under
   [MotionExporter], change it to ExporterDLL= and save. The mod wrote that
   line. If it names another DLL, leave it.
4. Delete these files from the game folder (some may not be there):

   winmm.dll
   Core\LazySF2PatchNet.dll
   Core\LazySF2PatchTacview.dll
   Menu\LazySF2PatchLobby.cat
   lazysf2.log
   lazysf2-tacview.log
   lazysf2-net.log
   lazysf2.ini
   lazysf2.manifest.txt
   LazySF2Patch-LICENSE.txt
   LazySF2Patch-THIRD_PARTY_NOTICES.txt
   LazySF2Patch-README.txt (this file)

Do not delete the Core folder: it is the game's own.

5. If you recorded flights for Tacview, the mod also put an add-on in
   %APPDATA%\Tacview\AddOns\LazySF2Patch. Delete that folder.

The game is then as it was without the mod.


If it does not work
-------------------
The mod writes lazysf2.log in the game folder each time the game starts, or in
%LOCALAPPDATA%\LazySF2Patch if it cannot write there. If the game is under
Program Files, also look under %LOCALAPPDATA%\VirtualStore. Send the log with
your report, and say which version of Windows you have. If there is no log, say
that too, and quote any message that Windows shows.
