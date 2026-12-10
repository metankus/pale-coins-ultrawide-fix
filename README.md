# Pale Coins Ultrawide Fix

[![Download](https://img.shields.io/github/v/release/metankus/pale-coins-ultrawide-fix?label=download&style=flat-square)](https://github.com/metankus/pale-coins-ultrawide-fix/releases/latest) [![Downloads](https://img.shields.io/github/downloads/metankus/pale-coins-ultrawide-fix/total?style=flat-square)](https://github.com/metankus/pale-coins-ultrawide-fix/releases)

An **ultrawide / widescreen fix for Pale Coins** on PC (21:9, e.g. 3440x1440): Hor+ view without stretching, HUD position options, menus kept in the centered 16:9 area.

**[Download the latest version](https://github.com/metankus/pale-coins-ultrawide-fix/releases/latest)** (the `.zip` under Assets) and extract it into the game folder. Details below.

## What it does

- Gameplay: the camera is widened to your screen's aspect ratio (Hor+). You see
  more of the world on the left and right; pixels stay square and sharp.
  Lighting, darkness, fog, water and other effects cover the full width.
- Rooms that are narrower than your screen (many smaller areas are exactly one
  16:9 screen wide) have nothing more to show: the game frames them with black
  bars, and the mod puts those bars at the screen edges so the room stays
  centered.
- Gameplay HUD: by default halfway between the screen edges and its original
  position. Can be moved to the edges or kept in the original position - see
  CONFIGURATION. The quick access bar stays centered.
- Menus (inventory, map, journal, player window, skills, options), dialogue
  boxes, shops and popups stay in the centered 16:9 area at their original
  size, like in the original game. The darkened background behind them covers
  the full width.
- The title screen, character creation, the intro and loading screens stay
  16:9 with black bars, because their art is made for 16:9.

The mod only does something when the game window is wider than 16:9. On a 16:9
or 16:10 screen, or in a 16:9 window, the game looks exactly like the
original. It costs well under 0.1 ms per frame on average.

## Installation

1. Open the game folder: in Steam, right-click Pale Coins >
   Manage > Browse local files.
   (Usually C:\Program Files (x86)\Steam\steamapps\common\Pale Coins)
2. Copy version.dll and ultrawide.ini into that folder, next to
   Pale Coins.exe.
3. Start the game and set Game Options > Graphics > Display Mode to
   Fullscreen or Borderless Fullscreen. The game then uses your monitor's
   full resolution and the mod fills the extra width automatically.
   (The Resolution option only applies to Windowed mode, where the game keeps
   a 16:9 window and the mod stays inactive.)

## Configuration (ultrawide.ini)

```
[Ultrawide]
Enabled=1        1 = mod on, 0 = mod off
Hud=between      between = halfway between the edges and the center (default)
                 edges   = HUD at the screen edges
                 center  = HUD in the centered 16:9 area (original position)
HudAspect=0      Width of the area the HUD spreads over with Hud=edges, as an
                 aspect ratio, e.g. 21:9, 2.0 or 16:10. 0 = the whole screen.
                 Useful on very wide screens to keep the HUD closer to the
                 center. Hud=between moves the HUD half of that distance.
```

```
[Debug]
Log=1            1 = write a short ultrawide_log.txt into the game folder
```

Hud and HudAspect can be changed while the game is running: save the file and
the HUD moves within about two seconds. Enabled and Log need a restart.
The ini file is optional; without it the values above are used. Comments in
the file must be on their own lines (starting with ;), not after a value.

## Uninstall

Delete version.dll, ultrawide.ini and ultrawide_log.txt from the game folder.
The mod does not modify any game files or saves, so it can be added or removed
at any time.

## Compatibility

- Made for the Steam version of Pale Coins (Windows, Steam build 27127876,
  version 1.2.1). Other versions are untested.
- Tested at 3440x1440 in fullscreen, including several days of normal play.
  Other resolutions and aspect ratios use the same code but are untested.
- Do not combine it with another mod that also uses a version.dll file. Mods
  in the game's own mods folder are not affected.
- Linux / Steam Deck (Proton), untested: Proton needs a DLL override. Set the
  game's launch options to:
   ```
   WINEDLLOVERRIDES="version=n,b" %command%
   ```
- After a game update: the mod checks at startup that it finds everything it
  needs. If anything is missing it does not switch on at all (the log says
  "NOT active") and the game runs as without the mod, instead of half
  working.

## FAQ

**My antivirus complains about version.dll.**

The mod is a proxy DLL that the game loads instead of the Windows
version.dll. It forwards everything to the real one and changes the game's
rendering in memory. Heuristic scanners sometimes flag this technique. The full source code is in this repository.

**Why do some rooms still have black bars?**

Those rooms are only one 16:9 screen wide; there is nothing beyond their
walls to show. The game itself frames them the same way when a room is
smaller than the screen.

**Something looks wrong.**

Please report it with a screenshot, your monitor resolution, the display
mode and the ultrawide_log.txt file from the game folder.

## How it works

version.dll is a proxy of the Windows system library. When the game starts it
redirects a few GameMaker built-in functions in memory. In gameplay rooms it
raises the game's maximum aspect ratio, so the game's own scaling code builds
a wider camera and screen surface; the GUI layer is kept at the original 16:9
size in the middle of the screen, and the gameplay HUD is moved outwards. The
game files on disk are never changed.

The source code can be built with Visual Studio 2022 (C++ x64 build tools) by
running build.bat; the result is build\version.dll.

## More mods

Other ultrawide fixes and mods: [metankus/Mods](https://github.com/metankus/Mods).
