# Lone Echo Multiplayer

An unofficial mod that lets two people play the Lone Echo story (PC, version 3.17.4) together.

**You both need your own copy of the game.** Nothing from the game is in this repository: the mod
reads what it needs (such as Jack's model) from your own install.

## What it does

- **Online rooms with a 5-letter code.** Or connect straight to an IP address.
- **Voice chat** that comes from where your friend is standing, with a mute button.
- **You see each other as Jack**: head, hands and fingers follow the other player.
- **The story is synced**: voice lines, areas, the host's dialogue answers, Liv and the robots, doors, buttons,
  cut panels, plugs, levers and things you carry. A friend who joins late gets the host's save and catches up.
- **Bots**: the host can add up to three Jacks that roam around.
- **It uses the game's own MULTIPLAYER button** in the main menu.
- **Keyboard and mouse mode**: play on a monitor without a headset.

## Installing

1. Download **LoneEchoMP-Setup.exe** from this repository's Releases page.
2. Close Lone Echo, run it, press INSTALL. It finds the game by itself (or use BROWSE).
3. For room codes and voice chat, press APP IDS and enter your Photon App IDs (see below). If a
   `loneecho_mp.ini` with IDs lies next to the installer, it uses those.

Open it again any time: it checks GitHub for a newer version and the button turns into UPDATE.
It also checks that your game is the version the mod supports (3.17.4); if not, update Lone Echo in the
Meta Horizon app. UNINSTALL removes everything it added. It never replaces the game's own files. Windows may warn
about it because it isn't signed.

## Playing

1. One player: MULTIPLAYER > HOST A GAME. Tell your friend the code.
2. The other: MULTIPLAYER > JOIN A GAME, type the code, JOIN.
3. The host: SINGLEPLAYER, and start or load the story. The friend can stay in the main menu and is brought to
   the host's place with a copy of the host's save (in its own slot, `mp_host`; your own saves are not touched).

Bots: the host presses ADD BOT in that menu, or F2 while playing (F3 removes one). They are company only: they
open nothing and don't count for the story.

Mute with the MICROPHONE button in that menu or with F9. The microphone is only open while a friend
is in the room and you are not muted. Voice needs a room code; direct connections have none.

### Without a headset

Run `play_on_monitor.bat` from this repository (change the path in it if your game is somewhere else).
F1 shows all keys in the game. The main ones:

| Key | What it does |
| --- | --- |
| Mouse, W A S D, Space / Shift | look, fly, up / down |
| Right mouse | point; held on a button it presses it |
| Right + left mouse | grab (F = left hand) |
| Left mouse | use the tool in your hand |
| T (hold), then 1-4 | show the replies and pick one |
| 1-4, 5 | tools, put the tool away |
| B (hold) | look at the computer on your left arm |
| Q / E, C / V | thrusters, boost / brake |
| Esc or M, Tab | menu, free the mouse |

## State of the project

Early and experimental. Back up your saves (`_local\saves` in the game folder) first.

Tested so far only with two copies on one PC in keyboard mode, with test tones for voice: rooms, reconnecting,
voice and mute, the start of every chapter with both players, dialogue answers, carrying and throwing things,
plugs, levers, cutting, dying, joining late, bots, and the tutorial up to the end of the scanner lesson (hosting).

Not tested yet: two real PCs, a real headset, a real microphone, and playing the later missions through to the end.

Known problems: the joining game crashed once while entering a room in one of four tries; joining again worked.

Limits: two players per game, plus bots. Fingers don't wrap around held objects, and Jack's legs don't move.

**Both players need the same version of the mod.** 0.2.0 can't play with 0.1.x.

## Building

Needs Windows and Visual Studio with the C++ tools.

    build.bat           the mod: build\dinput8.dll
    build_photon.bat    online rooms and voice: build\loneecho_photon.dll (optional)
    build_installer.bat build\LoneEchoMP-Setup.exe, with both files inside (C# compiler from Windows)
    install.bat         for development: copies the files into the game (edit GAME= if needed)

Without `loneecho_photon.dll` or without App IDs the mod still works, by IP address only (UDP 6800).

### Photon (online rooms and voice)

1. Get the **Photon Realtime Core SDK 6** for Windows from https://www.photonengine.com and unpack it.
   It is not included here. Set `PHOTON_SDK` to the folder that contains `RealtimeCore\`.
2. In the [Photon dashboard](https://dashboard.photonengine.com) create one **Realtime** app and one
   **Voice** app. If sign-in fails with error 32755, tick "Allow anonymous clients to connect" for both.
3. Put both App IDs under `[photon]` in `bin\win7\loneecho_mp.ini` in the game folder. Both players
   need the same IDs. **Don't commit your IDs.**

## What's where

| Folder | What it is |
| --- | --- |
| `src/fakehmd` | the mod: menu, networking, sync, Jack, bots, keyboard mode |
| `src/photon` | online rooms and voice chat |
| `installer` | the installer / updater window (one C# file) |
| `tools` | test and research scripts (Python with frida, capstone, pefile); many are one-off experiments |
| `docs/TECHNICAL.md` | how it all works, file formats and engine findings |

## Making a release

1. Raise the number in `version.txt`, run the three build scripts.
2. Create a GitHub release with the tag `v` + that number and attach `dinput8.dll`,
   `loneecho_photon.dll` and `LoneEchoMP-Setup.exe` from `build\`. All installers now offer the update.

The installer checks every download against the SHA-256 that GitHub shows for it. Both players should
use the same version.

## Not affiliated

Fan project, not made or approved by Ready At Dawn, Meta or Photon. Lone Echo and its characters
belong to their owners.
