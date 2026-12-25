# Clawz for the GDK versions (1.26.51.1, 1.26.71.1): what is in, what is not

Everything is free: no account, key or activation, and the client itself needs no server. 46 modules, the same in every version.

| Tab | Modules |
| --- | --- |
| HUD | Watermark, Module List, FPS Counter, Ping, Server Info, CPS Counter, Coordinates, Keystrokes, Armor HUD, Item Counter, Combo Counter, Hive Stats, Tab List, Custom Crosshair, Center Crosshair, Hotbar Animations, Game Chat (moves / resizes the game's own chat) |
| Render | Fullbright, Motion Blur, Hit Color, Aspect Ratio (with "Stretch HUD"), Fog, No Render |
| Movement | Toggle Sneak, Toggle Sprint, Auto Sprint |
| Player | Zoom, Freelook, FOV Changer, Static FOV, Smooth Camera, China Hat, Jump Circles, No Hurt Cam, Viewmodel, Swing |
| World | Time Changer, Weather Changer, Hitboxes, Waypoints, Block Overlay, Break Progress, Item Physics |
| Misc | Entity Smoothing, Unlock FPS, Anti-AFK, Hive Utils |

Also in: HUD editor, saved configs, keybinds, themes, menu size and layout, live previews.

## HUD elements
All of them have the same card settings (fill solid / gradient / none, colors, border and its width, accent bar on any side,
shadow, corners); the text ones also padding, height, minimum width, text size, label position and color, text color,
font, brackets and text shadow. "Use this look on every HUD element" copies one element's style to the others.
Code: `gdk\Dll\src\modules\hud\hudstyle.*` (a new element derives from `StyledHud` and calls `AddStyle()`).

## Different in 1.26.71
- Ping, packet loss: the client's RakNet connection is gone from the game, everything is NetherNet, so only that is read.
- Server Info: the server's display name for the featured servers isn't read (its new place is unknown: UNKNOWN.md). The name you
  saved the server under or the address you typed is shown instead.

## Different from 1.1.5
- Ping / packet loss: read from the game's connection objects, NetherNet and RakNet. The average is our own: the game's one sinks to 0 on NetherNet.
- Clicks (CPS Counter, Keystrokes, crosshair): from the GameInput readings the game polls, not from window messages.
- Motion Blur runs on the finished world before the game draws its UI on it, so the UI can't be blurred ("Keep HUD sharp"; off = the finished frame, HUD included, Trails smear it too). Extra style "Natural"; no "Only in-world", "Smooth sampling" and "Accurate perspective" switches: always on (user: too complicated).
- Fullbright: Brightness is in % of Night Vision, not a light level: it uses the game's own Night Vision light.
- Fog: no Opacity and no separate sky fog. The game gives the renderer one color plus a start and an end distance
  (LevelRendererPlayer +0x42C..+0x440); how the two are mixed is in its compiled materials. Whether the color's alpha is used
  there: TODO-VERIFY.
- Anti-AFK (needs the game to keep ticking, also when its window is not focused: TODO-VERIFY) jumps once instead of sending a slightly moved position: 1.26 reports the player's input every tick.

## Left out
| 1.1.5 module | Why |
| --- | --- |
| Custom Chat, Nametags | not wanted here (user's decision) |
| Shaders, Dynamic Lights | no shaders here (user's decision); Dynamic Lights was part of the same post pass |
| Chunk Fix, Freeze Fix, Performance | fixes for bugs of the 1.1.5 engine, made for its code; not known to be needed here |
| Sneak Fix | for 1.1.5's server echo of the sneak flag; not looked at on 1.26 |
| Smooth Sneak | gives 1.1.5 the sneak camera of newer versions |
| Fullscreen | the game has its own fullscreen video option (`options.fullscreen`); whether it also has a key for it: TODO-VERIFY |
| Skybox, Resource Packs, First Person Body | not main features; possible later, each needs its own engine work |
