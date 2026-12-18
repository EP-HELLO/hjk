# HJK

HJK is the game engine underneath **Jedi Knight Luminous**, a fan remaster of Star Wars Jedi Knight: Jedi Academy.
It is a fork of [OpenJK](https://github.com/JACoders/OpenJK), the community-maintained Jedi Academy engine.

In Jedi Knight Luminous, HJK still runs the whole game: combat, AI, Force powers, scripting, saves and
levels. Instead of drawing the world itself, it streams what is happening each frame to a separate
Unreal Engine 5 renderer, which draws it with modern lighting and effects.

This repository holds the HJK source, published under the GPL v2 to match the HJK binaries shipped with
each Jedi Knight Luminous release.

## For players

You don't need anything from this repository to play. Install Jedi Knight Luminous with its installer
and start it from the **Jedi Knight Luminous** shortcut.

HJK isn't meant to be run on its own. `hjk.x86_64.exe` is started by the Jedi Knight Luminous renderer,
and launching it directly is not supported.

## What's different from OpenJK

HJK is single-player Jedi Academy only, on 64-bit Windows. Compared with OpenJK it:

- **Streams the scene to Unreal.** The renderer (`code/rd-vanilla`, mainly `rd_ue5_bridge.cpp`) writes
  each frame's camera, entities, models, skeletal animation, lights and effects into shared memory for
  the Unreal renderer to read. The layout is defined in `code/rd-vanilla/unreal_bridge_shared.h`.
- **Reports gameplay events.** The game and cgame code (`code/game`, `code/cgame`) send the events
  the renderer needs to stage effects, such as deaths, body effects and weapon fire.
- **Keeps its own files.** The executable is `hjk.x86_64.exe` and the game DLL lives under `HJKGame\`,
  so HJK's saves and config never mix with a normal Jedi Academy or OpenJK install.

Gameplay itself is mostly unchanged from OpenJK.

## Building

HJK builds the same way as OpenJK, with CMake and Visual Studio, for 64-bit Windows only (the bridge
uses Windows shared memory). From the repository root:

```
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 ^
  -DBuildMPEngine=OFF -DBuildMPDed=OFF -DBuildMPGame=OFF -DBuildMPCGame=OFF ^
  -DBuildMPUI=OFF -DBuildMPRdVanilla=OFF -DBuildMPRend2=OFF
cmake --build build --config Release
```

This produces the three files HJK ships: `hjk.x86_64.exe`, the renderer `rdsp-vanilla_x86_64.dll`, and
the game DLL `jagamex86_64.dll`. Set `-DHJKStageDir=<folder>` to have the build copy them into that
folder in the shipped layout (the game DLL under `HJKGame\`).

## Releases and source

Each Jedi Knight Luminous release is published here as a single commit, tagged with the release version
(for example `v0.1`). The tag is the exact source the shipped HJK binaries were built from. Day-to-day
development happens elsewhere, so this repository only changes when a release ships.

## License

HJK is free software under the **GNU General Public License v2**, the same as OpenJK. See
[LICENSE.txt](LICENSE.txt).

The one exception is `code/rd-vanilla/unreal_bridge_shared.h`, the shared-memory layout, which is
**MIT-licensed**. Its licence is at
the top of the file.

The Jedi Knight Luminous Unreal renderer is a separate program that talks to HJK only through shared
memory. It is not part of this repository and is not covered by its licence.

## Credits

- Raven Software, for Jedi Academy and its 2013 source release.
- The [OpenJK contributors](https://github.com/JACoders/OpenJK/graphs/contributors), whose work HJK is
  built on. OpenJK's original README is kept as [README-OpenJK.md](README-OpenJK.md).

## Disclaimer

Jedi Knight Luminous and HJK are unofficial fan projects. They are not affiliated with, endorsed by or
supported by Lucasfilm, Disney, Raven Software, Activision or Aspyr. Star Wars and Jedi Academy are
trademarks of their respective owners. You need your own copy of Jedi Academy to play.
