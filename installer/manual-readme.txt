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
   next to StrikeFighters2.exe. Windows may ask for administrator rights.
5. Start the game as usual. Options > Graphics now shows Display Mode and
   Screen.

The mod's settings are in the game's Options.

For Tacview recordings there is also an add-on for Tacview, as a separate zip
on the release page. INSTALL.md in the project says where it goes.


Update
------
Close the game, and extract the new zip into the game folder. Replace the files
that are there.

You can also run the installer over a manual install. After that, remove the
mod from Installed apps in Windows.


Remove
------
Close the game, and delete these files from the game folder (some may not be
there):

  winmm.dll
  lazysf2.log
  lazysf2.ini
  lazysf2.manifest.txt
  LazySF2Patch-LICENSE.txt
  LazySF2Patch-THIRD_PARTY_NOTICES.txt
  LazySF2Patch-README.txt (this file)

The game is then as it was without the mod. The mod changes no game files.


If it does not work
-------------------
The mod writes lazysf2.log in the game folder each time the game starts, if that
folder is writable. Send it with your report, and say which version of Windows
you have. If the game is under Program Files, Windows may have put the log
under %LOCALAPPDATA%\VirtualStore instead. If there is no log, say that too,
and quote any message that Windows shows.
