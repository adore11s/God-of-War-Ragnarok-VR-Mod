# God of War Ragnarök VR Mod

Play **God of War Ragnarök (PC)** in VR. Every frame is drawn in true 3D for each eye with full head tracking, and you can switch to a first-person view through the eyes of Kratos or Atreus and fight with your own hands. Works with the Steam and Epic versions of the game.

> ⚠️ **Work in progress.** It is playable but not finished; expect rough edges. First person and the motion controls are still being tuned.

## What the mod does

**In VR**

- **True 3D for each eye.** The game is drawn separately for each eye, with full head tracking.
- **Rendering method:** Native (both eyes every frame, the default) or Mono (one picture for both eyes, the fastest), set in the VR settings panel.
- **DLSS in VR.** Each eye keeps its own DLSS history and motion, so edges stay sharp and stable.
- **A square VR picture** that matches your headset's resolution automatically (or a size you choose), whatever your monitor's resolution.
- **The window on your monitor** is 1280 x 720 while VR runs, with a sharp, full-size HUD. Drag its edges to resize it; it stays 16:9. Your normal window comes back when VR ends.
- **Game settings:** no need to change them. The installer does it.
- **VR settings:** in the game's pause menu, a panel appears on the right. Point a controller and pull its trigger.
- **Cheats:** next to the VR settings panel, an **ENABLE CHEATS** window sets your damage and health up to 200 %, or Invincible.
- **Welcome windows:** on the first start, a few short windows in the headset show you how to play.
- **Menus:** tap all **four face buttons** for Options / ☰ (Meta Quest: the left **☰** button works too). Hold them for the game menu (map, skills, inventory).
- **Xbox or PlayStation (PS VR2) controls**, with matching button icons in the game (VR settings panel). With [PSVR2 Toolkit](https://github.com/BnuuySolutions/PSVR2Toolkit) installed, the game's adaptive triggers play on PS VR2 Sense controllers; its haptics need PSVR2 Toolkit v1.0.0 or newer (without it you feel normal rumble) ([how](GUIDE.md#ps-vr2-adaptive-triggers-and-haptics)).
- **The compass shows where you look** with your head, in first and third person.
- **Rumble.** The game's controller vibration plays on your VR controllers.

**First person** (only playing in third person? Skip this part: your controllers work like a gamepad)

- **First person on / off:** hold your right hand next to your head and press **○ (PS VR2) / B (Meta Quest, Index)**. Press it while walking for gameplay, or during a cutscene for cutscenes. You can see your whole body.
- **Kratos and Atreus:** first person works for whoever you play.
- **Your body follows you.** It turns where you look, stays under your head when you lean or step, and crouches when you crouch.
- **Motion controls:**
  - **Fists:** light attacks.
  - **Leviathan Axe:** light attacks, throwing and recalling (**△ / Y**).
  - **Blades of Chaos:** light attacks, throwing them on their chains, and spinning them (**△ / Y**).
  - **Draupnir Spear:** hold **✕ / A** to take it out; light attacks and throwing.
  - **Blade of Olympus:** light attacks; it feels the heaviest of all the weapons.
  - **Shield:** squeeze the left grip fully.
  - **Spartan Rage:** bring both hands down hard for the heavy attack.
  - **Atreus' bow:** take an arrow over your left shoulder, draw the string with your hand and let go to shoot. Hold the right trigger while you draw for the runic attack.
  - **Atreus' Mask:** reach to your left hip and squeeze the grip.
- **Weapons have weight**, and every hit lands where the weapon really is.
- **Finger detection.** Hover your fingers over the grip buttons and Kratos' fingers curl.
- **Health and Spartan Rage bars** above your **left hand** (while the game shows them).
- **3D audio:** sounds follow your head.
- **Finishers** play in third person; first person can be picked in the VR settings panel. Boss finishers play like cutscenes.
- **In the VR settings panel:** smooth or snap turning; motion controls on or off (off: the controllers work like a gamepad); hand angle; manual climbing; manual rowing (row the boat with the paddle in both hands); compass Always or Hand at head; aiming Hold or Press; camera closer in third person.

## Install

1. Open your God of War Ragnarök folder. In Steam: right-click the game → **Manage** → **Browse local files**. In the Epic Games Launcher: the game's **⋯** menu → **Manage** → the folder icon.
2. Copy this whole **`GOWR_VR_MOD`** folder into it.
3. Double-click **`Install VR mod.cmd`** in the `GOWR_VR_MOD` folder. You only do this **once** (and again after downloading a new version).
4. From now on, put your headset on and start the game as usual, from Steam, Epic or `GoWR.exe`.

VR turns on by itself as soon as the game starts. Using Virtual Desktop (**VDXR**) or another OpenXR runtime instead of SteamVR? Connect your headset to it first. The mod's settings file (`gowrvr.ini`) is created by itself the first time; every setting is explained in **[GUIDE.md](GUIDE.md)**.

## Controls

| Button | What it does |
|---|---|
| **○ (PS VR2) / B (Meta Quest, Index) next to your head** | First person on / off - press it while walking for gameplay, during a cutscene for cutscenes |
| **Tap all four face buttons** | Options / ☰ |
| **Hold all four face buttons** | Game menu (map, skills, inventory) |

**First person with motion controls**

| Action | How |
|---|---|
| **Equipping the axe** | Reach over your right shoulder and squeeze the grip |
| **Equipping the Blades** | Reach over your left shoulder and squeeze the grip |
| **Throwing the axe / Blades** | Hold the left trigger, then throw |
| **Fist combat** | PS VR2 / Index: rest your fingers on the grips. Meta Quest: press Y |
| **Equipping the bow (Atreus)** | Reach over your right shoulder and squeeze the grip |
| **Drawing an arrow (Atreus)** | Hold the left trigger over your left shoulder |
| **Runic attack (Atreus)** | Hold the right trigger while you draw |

## Uninstall

Double-click **`Uninstall VR mod.cmd`** in the `GOWR_VR_MOD` folder. It moves the mod's own files to the **Recycle Bin** (nothing is deleted for good) and puts the game settings it changed back. **Your saves and the game's files are never touched.**

## Something went wrong?

Open an issue on the mod's GitHub page (**Issues** → **New issue**) with a few words on what you were doing, and attach:

| What happened | Send |
|---|---|
| **The game crashed** | The newest **`crash_<date>.txt`** from **`gowrvr_logs\crash_reports`** in your game folder |
| **Something looks or works wrong, the game froze, or VR did not start** | **`gowrvr_logs\gowrvr.log`** from your game folder, right after quitting the game (if you have started the game again since, send **`gowrvr.prev.log`** too) |
| **The install or uninstall window showed an error** | A screenshot of that window |
| **The bug happens at a certain place in the game** | A copy of your save (see below) |

The mod writes these files itself while the game runs (`gowrvr.log` is started fresh each time; the run before is kept as `gowrvr.prev.log`).

None of these files contain your user name or other personal information.

**Sending your save:** close the game, then double-click **`Copy my save.cmd`** in the `GOWR_VR_MOD` folder. It puts a zip named **`GoWR_VR_save_<date>.zip`** on your Desktop. Attach that zip to your issue. **Your saves are only read, never changed, moved or deleted.** The tool won't run while the game is open, and the zip holds no account name or ID.

## Known bugs (fixes coming soon)

- **The window on your monitor** may cut off the HUD's left and right corners.

## Open source

The mod is free and open source under the **MIT license**. The full source code is in the [`source`](source) folder.
Anyone can fix, improve or build on it: see **[CONTRIBUTING.md](CONTRIBUTING.md)**.
The mod includes the official OpenXR loader and JsonCpp: see **[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)**.

## Support the mod ☕

The mod is free for everyone, and it always will be. Donating is never required. If you enjoy it and want to help me make more VR mods, any support on **[Ko-fi](https://ko-fi.com/frenchiecore)** is very much appreciated. Thank you!

*Not affiliated with Sony Interactive Entertainment or Santa Monica Studio. No game files are included.*
