# Lone Echo Multiplayer

An unofficial mod that lets two people play the Lone Echo story (PC, version 3.17.4) together.

**You both need your own copy of the game.** Nothing from the game is in this repository: the mod
reads what it needs (such as Jack's model) from your own install.

## What it does

- **Online rooms with a 5-letter code.** Or connect straight to an IP address.
- **Voice chat** that comes from where your friend is standing, with a mute button.
- **You see each other as Jack**: head, hands and fingers follow the other player.
- **Doors, buttons, story steps and moving objects are synced.**
- **It uses the game's own MULTIPLAYER button** in the main menu.
- **A fake headset** for testing on a monitor without VR.

## Playing

1. One player: MULTIPLAYER > HOST A GAME. Tell your friend the code.
2. The other: MULTIPLAYER > JOIN A GAME, type the code, JOIN.
3. Both: SINGLEPLAYER, and load the same part of the story.

Mute with the MICROPHONE button in that menu or with F9. The microphone is only open while a friend
is in the room and you are not muted. Voice needs a room code; direct connections have none.

## State of the project

Early and experimental. Back up your saves (`_local\saves` in the game folder) first.

Tested so far only with two copies on one PC, using the fake headset and test tones for voice: rooms,
reconnecting, voice and mute, both players in the story, story steps, and an M-205 door (over a
direct connection).

Not tested yet: two real PCs, a real headset, a real microphone, the F9 key, and carrying objects as
the joining player.

Limits: two players per game. Both must be in the same part of the story to see each other. Fingers
don't wrap around held objects, and Jack's legs don't move.

## Building

Needs Windows and Visual Studio with the C++ tools.

    build.bat           the mod: build\dinput8.dll
    build_photon.bat    online rooms and voice: build\loneecho_photon.dll (optional)
    install.bat         copies them into the game (close it first; edit GAME= if yours is elsewhere)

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
| `src/fakehmd` | the mod: menu, networking, sync, Jack, fake headset |
| `src/photon` | online rooms and voice chat |
| `installer` | double-click installer to send to a friend with the built files and the ini |
| `tools` | test and research scripts (Python with frida, capstone, pefile); many are one-off experiments |
| `docs/TECHNICAL.md` | how it all works, file formats and engine findings |

## Not affiliated

Fan project, not made or approved by Ready At Dawn, Meta or Photon. Lone Echo and its characters
belong to their owners.
