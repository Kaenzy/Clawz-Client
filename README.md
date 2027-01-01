<div align="center">

<img src="docs/banner.png" alt="Clawz" width="100%">

<br><br>

[![Download](https://img.shields.io/github/v/release/Kaenzy/Clawz-Client?style=for-the-badge&label=Download&color=A78BFA&labelColor=1C1B25)](https://github.com/Kaenzy/Clawz-Client/releases/latest)
![Minecraft](https://img.shields.io/badge/Minecraft-1.26.71_·_1.26.70_·_1.26.51_·_1.1.5-A78BFA?style=for-the-badge&labelColor=1C1B25)
[![License](https://img.shields.io/badge/License-do_what_you_want-A78BFA?style=for-the-badge&labelColor=1C1B25)](LICENSE)

<br>

<a href="https://discord.gg/7mes2t2Sym"><img src="docs/discord.png" alt="Join the Discord" width="300"></a>

<br><br>

<img src="docs/menu.png" alt="The menu in the game" width="90%">

</div>

## Play

1. Get `Clawz.exe` from [Releases](https://github.com/Kaenzy/Clawz-Client/releases/latest)
2. Pick your version, press **Play**
3. **Right Shift** opens the menu

Needs the [.NET Desktop Runtime](https://dotnet.microsoft.com/download/dotnet/8.0) 8 or newer. Older Minecraft versions come from [Bedrock Launcher](https://github.com/BedrockLauncher/BedrockLauncher/releases/latest).

<div align="center"><img src="docs/launcher.png" alt="The launcher" width="70%"></div>

## What's in it

**HUD** · keystrokes, CPS, FPS, ping, armor, item counter, tab list, draw your own crosshair<br>
**Render** · motion blur, fullbright, stretched resolution, fog, hit color, resource packs in-game<br>
**Player** · zoom, freelook, snaplook, FOV, viewmodel, swing, smooth camera, skin stealer, text hotkeys, fast inventory<br>
**World** · waypoints, hitboxes, time and weather changer, block overlay<br>
**1.1.5 only** · Java shader packs, custom skies

Plus a HUD editor, saved configs and keybinds for everything.

## What's next

Clawz keeps going: more Minecraft versions are planned. New ones show up in the launcher by themselves.

## Build it yourself

```
git clone --recursive https://github.com/Kaenzy/Clawz-Client.git
cd Clawz-Client
release.bat
```

Needs Visual Studio 2026 with C++, the .NET SDK 8+ and Python 3. The launcher and the DLLs end up in `release`.

| Folder | |
| --- | --- |
| `1.1.5` | client for 1.1.5 |
| `gdk` | client for everything newer |
| `1.26.51` `1.26.70` `1.26.71` | offsets and signatures per version |
| `shared` | menu, modules, launcher |

## License

Completely open source. Take it, change it, fork it, put it in your own client. Credit would be nice, but you don't have to.

Libraries, fonts and the cat model keep [their own licenses](docs/THIRD-PARTY.md).

<sub>Not an official Minecraft product. Not approved by or associated with Mojang or Microsoft.</sub>
