<p align="center">
  <img src="docs/logo.png" width="140" alt="OpenStorm4 logo">
</p>

<h1 align="center">OpenStorm4</h1>

<p align="center">Run the PC version of Naruto Shippuden: Ultimate Ninja Storm 4 on an Xbox in Developer Mode.</p>

---

## What is this for?

OpenStorm4 is a launcher and compatibility layer for **Naruto Shippuden: Ultimate Ninja Storm 4** (the PC / Steam version). It lets you run the PC game on an **Xbox Series S|X in Developer Mode**, with **mods** and a **60 fps** target (the console versions are locked to 30).

> You need your own copy of the game. No game files are included or distributed here.

## How it works

The game is a normal Windows x64 program, and an Xbox app (UWP) is not allowed to run one directly. OpenStorm4 is that Xbox app: it loads the game's `NSUNS4.exe` itself and gives it the Windows functions it expects. Graphics go to Direct3D 11, and files, input, audio and the Steam calls are redirected to what the console allows.

**Features**
- Launcher menu: game status, settings and a mod manager, usable with a controller or a keyboard
- Plays at 60 fps in testing
- Game folder on internal storage or on a **USB drive**
- Mods: loose files in `data_win32` and the **NS4 Modding API**, with an on/off switch per mod
- Controllers: up to 4, with rumble. Keyboard too, including key binding in the game's options
- Switches and pickers for settings (NO-WAIT, lazy memory, trim, DLC, Modding API)
- Saves are kept for you, including when the game runs from a USB drive
- Automatic restart if loading gets stuck
- Readable logs: `current.log` and `previous.log`, each with a plain-words summary on top

## How to get started

1. **Get the app.** Download `OpenStorm4.appx` from the [Releases](../../releases) page.
2. **Install it.** Open the **Xbox Device Portal** of your console in a browser (Dev Mode must be on), go to *Add*, choose the `.appx` file and install it.
3. **Put the game files.** Copy the whole PC game folder (the one that contains `NSUNS4.exe`) and name it `Storm4`:
   - **Internal storage:** `D:\DevelopmentFiles\Storm4`
   - **USB drive:** a folder named `Storm4` in the root of the drive, for example `E:\Storm4`
4. **Start OpenStorm4** from the console's app list.

The launcher looks in internal storage first, then on USB drives. It shows where it found the game.

## How to set your mods

Everything goes inside the `Storm4` folder.

**Mods made for `data_win32`**
Put the files in a folder named `data_win32` inside `Storm4`, keeping the same sub-folders as the mod. For example:

```
Storm4\data_win32\...
```

**Mods for the NS4 Modding API**
1. Put the Modding API files in `Storm4`: the `d3dcompiler_47.dll` that comes with the API and the `moddingapi` folder.
2. Put each mod in its own folder:

```
Storm4\moddingapi\mods\<ModName>\
```

3. Optional: add an `info.txt` with `Name|Description|Author` to show a nice title and description in the launcher.
4. Open the launcher, go to **Mods**, and switch **Modding API** and each mod on or off. A mod folder ending in `_off` is turned off.

## Current status

| Mode | Status |
|---|---|
| Adventure | Crashes (runs out of RAM) |
| Boruto's Tale | Experimental |
| Free Battle | Perfect (game version **1.08** is recommended, fewer bugs) |
| Story Mode | Perfect |

**Story Mode note:** the first mission (Hashirama vs Madara) crashes. If you want to play it again, choose **Play this episode to the end**.
