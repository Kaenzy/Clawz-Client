# Clawz for the GDK versions (1.26.51.1, 1.26.70.3, 1.26.71.1): what is in, what is not

Everything is free: no account, key or activation, and the client itself needs no server. 57 modules in every version.

| Tab | Modules |
| --- | --- |
| HUD | Watermark, Module List, FPS Counter, Ping, Server Info, CPS Counter, Coordinates, Keystrokes, Armor HUD, Item Counter, Combo Counter, Hive Stats, Tab List, Custom Crosshair (also drawn pixel by pixel in its own editor), Center Crosshair, Hotbar Animations, Game Chat (moves / resizes the game's own chat) |
| Render | Fullbright, Motion Blur, Saturation (the world alone or the whole picture), Hit Color, Aspect Ratio (with "Stretch HUD"), Fog, No Render, Third Person Nametag (the game's own tag) |
| Movement | Toggle Sneak, Toggle Sprint, Auto Sprint |
| Player | Zoom, Freelook, Snaplook (hold to see behind you), FOV Changer, Static FOV, Smooth Camera, China Hat, Jump Circles, No Hurt Cam, Viewmodel (each hand on its own, or locked together), Swing, Fast Inventory (container screens open and close without the slide; optional: the inventory opens without waiting for the server, off by default), Close Recipe Book (inventory, crafting table and furnaces open without it), Center Mouse (the mouse starts in the middle of a screen) |
| World | Time Changer, Weather Changer, Hitboxes, Waypoints, Block Overlay, Break Progress, Item Physics |
| Misc | Entity Smoothing, Unlock FPS, Pause FPS Limit (on by default; only while nobody is at the game), No Auto Offhand, Text Hotkeys (messages and commands on keys), Skin Stealer (wear another player's whole skin, or save it), Hive Utils |

Also in: HUD editor, HUD Visibility (Settings: where the HUD shows, for all of it or single elements, and a key that hides it), saved configs, keybinds, themes, menu size and layout, live previews, Discord status (switch in the launcher's settings), DirectX version: default, 11 or 12 (Settings, from the next start with the launcher).

## HUD elements
All of them have the same card settings (fill solid / gradient / none, colors, border and its width, accent bar on any side,
shadow, corners); the text ones also padding, height, minimum width, text size, label position and color, text color,
font, brackets and text shadow. "Use this look on every HUD element" copies one element's style to the others.
Code: `gdk\Dll\src\modules\hud\hudstyle.*` (a new element derives from `StyledHud` and calls `AddStyle()`).

## Different in 1.26.70 and 1.26.71
- Ping, packet loss: the client's RakNet connection is gone from the game, everything is NetherNet, so only that is read.
- Server Info: the server's display name for the featured servers isn't read (its new place is unknown: UNKNOWN.md). The name you
  saved the server under or the address you typed is shown instead.

## Different from 1.1.5
- Ping / packet loss: read from the game's connection objects, NetherNet and RakNet. The average is our own: the game's one sinks to 0 on NetherNet.
- Keystrokes shows the movement keys set in Minecraft (ZQSD, arrows, mouse buttons), or keys chosen in its settings.
- Clicks (CPS Counter, Keystrokes, crosshair): from the GameInput readings the game polls, not from window messages.
- Weather Changer: Clear, Rain, Thunderstorm, Snow (the game's own, in every biome that has rain) or Unchanged, and "Falling": the game's own cherry petals, autumn leaves or pale oak leaves, under the open sky only. Distance = how far around the player; the area ahead is full right away while running.
- Motion Blur runs on the finished world before the game draws its UI on it, so the UI can't be blurred ("Keep HUD sharp"; off = the finished frame, HUD included, Trails smear it too). Extra style "Natural" (like the Java mod Natural Motion Blur: the hand stays sharp, in F5 players, mobs and items too). Name tags stay readable in every style except Trails (blends whole frames); no "Only in-world", "Smooth sampling" and "Accurate perspective" switches: always on (user: too complicated).
- Fullbright: Brightness is in % of Night Vision, not a light level: it uses the game's own Night Vision light.
- Fog: no Opacity and no separate sky fog. The game gives the renderer one color plus a start and an end distance
  (LevelRendererPlayer +0x42C..+0x440); how the two are mixed is in its compiled materials. Whether the color's alpha is used
  there: TODO-VERIFY.
- Anti-AFK: removed on the user's wish (2027-01-01). Its one jump never ended (a player's report; probably the game keeps `jumpDown` until the real key is let go, as it does with `up`). 1.1.5 still has its own.

## Left out
| 1.1.5 module | Why |
| --- | --- |
| Custom Chat, Nametags | not wanted here (user's decision) |
| Shaders, Dynamic Lights | no shaders here (user's decision); Dynamic Lights was part of the same post pass |
| Chunk Fix, Freeze Fix, Performance | fixes for bugs of the 1.1.5 engine, made for its code; not known to be needed here |
| Sneak Fix | for 1.1.5's server echo of the sneak flag; not looked at on 1.26 |
| Smooth Sneak | gives 1.1.5 the sneak camera of newer versions |
| Fullscreen | the game has its own fullscreen video option (`options.fullscreen`); whether it also has a key for it: TODO-VERIFY |
| Resource Packs | change packs while playing: Settings > Global Resources, then close Settings. The last picture stays for the 2 to 3 seconds of loading. |
| Skybox, First Person Body | not main features; possible later, each needs its own engine work |
