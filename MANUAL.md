# Lazy SF2 Patch manual

This manual shows the settings that the Lazy SF2 Patch adds to the game. All the settings are in the game's own Options screen. The game keeps them in your `Options.ini`. The mod does not use a settings file of its own.

A change takes effect when you leave the Options screen.

## Controls page

![Options, Control page](docs/images/options-controls.jpg)

The mod adds these items to Options > Control:

- **Mouse Pointer.** "Match Windows cursor" puts the game pointer on the Windows cursor. Use it if the pointer drifts, for example over a remote-desktop tool.
- **Pilot Twist.** When you look far to the side or behind, the view turns further and leans toward that side. This is the movement of a pilot who twists in the seat. The default is Off.
- **Head Tracking...** opens the Head Tracking window (see below).

The mod also keeps your controller bindings on the right device. There is no setting for this. The first time, it takes the order of your controllers from the control map. After that it remembers the order. If a controller is not connected when the game starts, its bindings stay in the map, but it sends no input. The keys for its axes still work. When you plug the controller in, it works at once, also during a flight. A controller that is new to the mod gets its place the next time you start the game. The mod does not change your control map. If you delete `%LOCALAPPDATA%\LazySF2Patch\devices.ini`, the mod takes the order from the control map again at the next start.

## Head Tracking window

![Head Tracking window](docs/images/head-tracking-popup.jpg)

With a head tracker, you lean forward to zoom in and lean back to zoom out. This window sets how far the view zooms. Each FOV value is the horizontal angle that you see on the screen. This is true when Aspect Ratio in Options > Graphics matches your monitor. Set it before you change the FOV values.

| Field | Range | What it does |
|---|---|---|
| Min FOV | 10 to 150 deg | The narrowest view. You get it when you lean fully forward. |
| Default FOV | 10 to 150 deg | The view with your head at rest. |
| Max FOV | 10 to 150 deg | The widest view. You get it when you lean fully back. |
| FOV follow speed | 0 to 600 deg/s | How fast the view zooms. 0 follows your head at once. |
| Dead zone | 0 to 20 % | The part of the lean range around rest that does not zoom. |
| Pilot Twist angle | 0 to 45 deg | The extra turn when you look far behind. |
| Pilot Twist lean | 0 to 6 cm | The lean when you look far behind. The view also moves up by half this value. |

Min FOV must not be more than Default FOV. Default FOV must not be more than Max FOV.

To set the values:

1. Type the new values.
2. To fill the FOV fields with the stock values, click **Stock values**. This sets Min, Default and Max FOV, FOV follow speed and Dead zone. It does not change Pilot Twist angle or Pilot Twist lean.
3. Click **Accept**. If a value is not correct, a red message shows the problem and the window stays open.
4. To discard your changes, click **Cancel** or push Esc.

The new FOV values apply to the next flight. If your head-tracking software has a dead zone, set Dead zone to 0.

## Gameplay page

![Options, Gameplay page](docs/images/options-gameplay.jpg)

The mod adds these items to Options > Gameplay:

- **Tacview Recording.** When this is On, the mod records each flight to a Tacview file. The files go to `Saved Games\ThirdWire\StrikeFighters2\Tacview\`. The default is Off.
- **HUD Clip.** When this is On, the HUD shows only on the HUD glass. The default is On.

In a Tacview recording, ground units, ships and placed targets show Tacview's own 3D models. The mod has a built-in table of unit names for this. To add a unit or change a row, make the file `Objects\LazySF2PatchTacview.ini` in your SF2 mod folder. Put only the rows you add or change in it, not a copy of the whole table, so you keep getting the built-in rows as they improve. The [built-in table](https://github.com/LazyWorksZA/lazy-sf2-patch/blob/master/tacview/LazySF2PatchTacview.ini) shows the format and the names. Each row is `SF2 name = Tacview Type | Tacview name | Tacview shape`, in the section `[TacviewGroundObjects]`. Your rows replace built-in rows of the same name. Buildings stay boxes, because Tacview has no building models.

## HUD Clip

![HUD Clip in the F-4E cockpit](docs/images/hud-clip.jpg)

In the stock game, the HUD symbols stay in front of your eye when you move your head. Thus they can float off the glass and over the canopy frame. With HUD Clip, the mod cuts the symbols at the edge of the glass. Cockpit parts in front of the glass also hide the symbols.

![Close-up: the pipper is cut at the glass edge](docs/images/hud-clip-closeup.jpg)

HUD Clip has an effect only in the cockpit view. Outside views and a hidden cockpit use the stock HUD.

The mod finds the glass from the cockpit files of the aircraft. If the names in the files do not agree, the mod looks for a cockpit part with "HUD" and "glass" in its name. If the cockpit has no glass part, the aircraft uses the stock HUD.

## Graphics page

The mod adds **Display Mode** to Options > Graphics. Select Fullscreen or Borderless. Borderless shows the game in a window without borders that covers the full monitor.

When the rows of the Graphics page do not fit, the page shows a scroll bar. Use the bar, the mouse wheel, or the keys Up, Down, PageUp, PageDown, Home and End.

**Draw Range** is at the bottom of the page, so scroll down to reach it. It has three values: Stock, Far and Max. Stock is the game's own draw distance. Far and Max keep towns, trees and placed objects visible further. Far and Max show towns and trees out to where they would still be about a pixel tall: Far 1.5 pixels, Max 0.75 pixels. When you zoom in, they show more, up to about 60 km. Nearby tiles come first. After a fast turn, far tiles fill in over about a second. Stock is about 6 km and 12 km. Far and Max use up to 256 MB more memory. The row follows the Graphics Detail Level: Low and Normal set Stock, High sets Far and Max sets Max. A preset level hides the row, as it does the other detail rows. Pick Customize to show the row and set it yourself. A change applies from the next flight. The setting is saved when you leave Options.

## Smart Scaling and Aircraft Draw Range

Two options help you see other aircraft. They are independent. They work best together.

**Aircraft Draw Range** is on the Graphics page (Stock or Extended). Stock is the game's own limit: it stops drawing other aircraft at about 13 km. Extended draws them out to 40 km, at their true size. This row does not follow the Graphics Detail Level. A change applies from the next flight.

**Smart Scaling** is on the Gameplay page (Off, On, or On, not up close). It draws distant aircraft larger, so they are as easy to see as in real life. On a modern screen, a jet at a few kilometres is smaller than one pixel. Smart Scaling makes it bigger by a factor that depends on the distance, the field of view and the screen width. The factor never goes above 10. With "On, not up close", aircraft inside 1 km keep their true size, and the full effect starts at about 1.8 km. Smart Scaling changes only aircraft. Your own aircraft is scaled too when an outside view sees it from far away. It does not change the pilot, ground objects or the cockpit mirror. A change applies when you leave Options.

Each player's own choice applies on that player's screen, also in multiplayer. The haze is the game's weather. The mod does not change it.

![Cockpit view, bench line-up of jets from 2 to 38 km: Smart Scaling Off above, On below](docs/images/smart-scaling-cockpit.jpg)

In the cockpit view, Off shows the nearest two jets of the line-up. On shows more of them.

![Wide view, bench line-up: Smart Scaling Off above, On below](docs/images/smart-scaling-wide.jpg)

In the wide view, Smart Scaling makes the far jets large enough to see.

![Aircraft Draw Range Stock above, Extended below, with Smart Scaling On](docs/images/aircraft-draw-range.jpg)

This view compares Aircraft Draw Range Stock and Extended, with Smart Scaling On in both. At true size, the far jets are smaller than one pixel, so Smart Scaling must be On to see the difference.

### Where the method comes from

The size curve is Sanpat's version 2 of a smart scaling formula. It is based on this research:

- G. Serfoss, *Improving Target Orientation Discrimination Performance in Air-to-Air Flight Simulation*, PhD dissertation, Arizona State University, May 2003 (DTIC ADA414893): https://apps.dtic.mil/sti/pdfs/ADA414893.pdf
- why485, *Smart Scaling Demonstration*, which compares Serfoss, Chihirobelmo, Sanpat v1, v1 clamped and v2: https://why485.itch.io/smart-scaling-demonstration
- Sanpat, v2 formula, Benchmark Sims forum, "About SmartScaling and future high-res monitors": https://www.benchmarksims.org/forum/showthread.php?28660-About-SmartScaling-and-future-high-res-monitors&p=463376&viewfull=1#post463376
- Sanpat (v1) and Chihirobelmo, Benchmark Sims forum, "g_fSmartScalingThreshold": https://www.benchmarksims.org/forum/showthread.php?26572-g_fSmartScalingThreshold
