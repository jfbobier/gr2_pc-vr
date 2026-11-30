# Gravity Rush 2 VR — a VR mod of the Gravity Rush 2 PC port

A **mod of the mod**: this fork adds a VR mode to [HayatoG's Gravity Rush 2 PC port](https://github.com/HayatoG/gr2_pc)
(version `v2026.10.24-a2e69a1`). Everything that is not VR is the upstream port, unchanged in behaviour; started
without VR the game plays flat as before.

![Native stereo, head turned 25° (OpenXR simulator capture)](docs/vr-stereo.jpg)

> No game files come with this project. You need your own copy of the game and a working install of the PC port.

## Features

- **OpenXR**, any runtime (SteamVR, Meta Quest Link / Air Link, Virtual Desktop, ...), with its own Vulkan queue.
- **Native stereo**: both eyes every frame (Vulkan multiview), the game's own post effects run per eye.
- **Your head turns the view**: the head rotation is applied to the game's camera at the point where the game hands it to
  the renderer, so rendering, culling, lighting, TAA history and post effects all see the same camera (no static
  textures). The camera **orbits around Kat** (the game's own look-at target), so she stays in the middle; the right
  stick stays yours. Head translation (leaning) moves the camera too.
- **Wider field of view** in the game's own camera (rendering *and* culling), held constant (the game narrows its FOV in
  some shots, which would otherwise magnify the picture), with the headset's full FOV while levitating.
- **World-locked HUD**: the HUD is a panel in front of the game's camera, so map markers and the levitation aim reticle
  sit on their targets; gauges stay in front of the camera (glance at them).
- **60 FPS and 1440p / 4K** through the community patches.
- Cut-scenes, menus and comics on a flat screen in front of you.
- **Recentre any time**: hold L3 + R3 (both sticks pressed) for a second, press F8, or use your headset's own recentre.
- The game's **motion blur is off in VR** (with the head camera every head turn is a camera turn, which smeared the picture).
- **Your saves wherever they are**: the launcher can use the saves of another copy of the port (a "save folder").
- A **basic log** by default (start-up, warnings, freezes, crashes; almost no writes while playing) and a debug log on demand.
- A fix in the port's movie player: looping movies that reached their end could spin forever (a freeze in comic scenes).

## Install (players)

1. Install the Gravity Rush 2 PC port `v2026.10.24-a2e69a1` and check that it plays (flat).
2. Download the latest `GR2-VR-v*.zip` from the [releases](https://github.com/jfbobier/gr2_pc-vr/releases), unzip it anywhere.
3. Start `GR2VR.exe` (Windows 10/11, uses the built-in .NET Framework 4.8), pick your port folder (the one with
   `Play Gravity Rush 2.exe`), start your headset's OpenXR runtime, then **Launch in VR**.

The launcher copies the VR game executable into the port's `out\` folder (the original is kept as
`tlg-probe.exe.original`), adds the OpenXR loader, installs the 60 FPS / resolution patches you pick and sets the port
launcher to windowed / vsync off. **Restore original** undoes all of it. Recentre: hold L3 + R3 for a second, press F8, or
use the headset's own recentre (the view also recentres after menus).

The window shows everything on one screen (no scrolling); the rarely changed settings (eye distance, world scale, OpenXR
runtime...) are under **Advanced...**, and **Defaults** puts every setting back.

**Saves**: by default the game uses the port folder's own `user\savedata`. If your saves are in another copy of the port, set
**Saves** to that copy's `user` (or `savedata`) folder; **Find** lists the copies with saves on the drive. Paths on a removable
drive are found again when it gets another letter on another PC.

An alternative script starter (no UI) is in [`portable/`](portable) for a copy of the port folder.

## Settings

| Setting (launcher / `gr2vr.json`) | Default | What it does |
|---|---|---|
| Render size `resolution` | 2160 | per-eye render: 1080, 1440 or 2160 (4K, strong GPU) |
| 60 FPS `fps60` | on | community 60 FPS patch |
| Stereo `stereo` | native | `native` (both eyes) or `mono` |
| Field of view `fov_scale` | 1.5 | game camera FOV factor (1.5 ≈ 70°), `auto` = the headset's own (heaviest, shown 1:1) |
| Levitation FOV `fov_scale_levitate` | auto | FOV while levitating / flying |
| Camera `camera_mode` | head | `head` (head turns the view) or `stick` (older: the head steers the game camera through the right stick) |
| Orbit `head_pivot`, `head_pivot_pitch` | 1, 1 | 1 = turning / nodding swings the camera around Kat, 0 = turns in place |
| `head_min_elevation` | -5 | the orbit never takes the camera lower than this (degrees) under Kat |
| `head_position` | on | leaning moves the camera |
| `head_level` | off | drop the game camera's up/down angle (level horizon) |
| HUD `hud` | world | `world` (in front of the game camera, markers on target) or `screen` (fixed in your view, shrunk to fit) |
| HUD size `hud_scale` | 1.0 | 1 = markers exact; bigger HUD = markers drift outwards |
| Motion blur `motion_blur` | off | the game's camera motion blur (it smears the picture at every head turn) |
| Saves `save_dir` | (empty) | the port folder's own saves, or another copy's `user` / `savedata` folder |
| Debug log `debug_log` | off | basic log: start-up, warnings, freezes, crashes; debug: also periodic telemetry and statistics (`out\logs`) |

## How it works (for modders)

All VR code lives in `port/gpu/shadps4/video_core/renderer_vulkan/vr/` (`gr2_vr.cpp`, `vr_multiview.cpp`); the
renderer calls in at a few points marked `VR:`. Shader-side changes are in `shader_recompiler/backend/spirv/`
(`EmitVrUi`, `emit_spirv_mv.cpp`). Opt-in with `GR2_VR=1`; every setting is an environment variable `GR2_VR_*`
(see `vr/launcher/Launcher.cs` for the mapping).

- **Camera hook**: the game copies its logical camera into a staging camera (image+0x102230c..0x10223ab); everything the
  renderer uses is derived from that copy. A 5-byte jump at image+0x1022371 goes to a small stub (`vr/headcam.s`) that
  writes `M' = M * X` (view matrix times a 4x4 published by the headset thread every frame: head rotation, orbit around
  the logical camera's look-at target at +0x130, head translation) and records the rotation rows in a ring, so each
  presented frame is matched to the exact head pose it was rendered with (the layer pose; the compositor only
  reprojects the latency). Code signatures are checked; another game version leaves the hook off.
- **FOV**: the projection rows are loaded at the same copy and scaled there (render and culling widen together).
- **HUD**: the game lays out its HUD for its own camera; each HUD vertex gets a per-frame homography (game screen ->
  direction of the game camera at a panel depth -> head camera -> rendered frustum), in the vertex shader epilogue.
- **Stereo**: multiview twin pipelines with a per-view clip offset; compute passes that write the stereo images run per eye.
- **Motion blur**: the full-screen pass with pixel shader `f696fe23` is left out of 3D frames (`GR2_VR_MOTION_BLUR=1` keeps
  it); `GR2_VR_SKIP` takes more shader hashes (`ps:` / `vs:` / `cs:`) to leave out the same way.
- **Saves**: `GR2_SAVE_DIR` (a `savedata` folder, or a folder that contains one) replaces `<user>/savedata` in
  `runtime_savedata.c`; settings, mods and caches stay in the port's `user` folder.
- **Logging**: in VR the port's periodic statistics (`TlgStats::enabled`), the audio report and the VR telemetry are written only
  with `GR2_VR_LOG=1`: every line is flushed, and a steady stream of them choked a USB drive. Flat play keeps `TLG_FRAME_STATS`.
- **Recentre**: `runtime_pad.c` hands the pad buttons to the VR layer (L3 + R3 held, F8); the runtime's
  `XrEventDataReferenceSpaceChangePending` (the headset's own recentre) recentres too.
- Developer hooks (pass log, shader skip list, constant / camera dumps) only with `GR2_VR_DEV=1` (flag files in
  `GR2_VR_DEV_DIR`, default `C:\temp\harness`).

## Build

- The port: as upstream (MSYS2 CLANG64, `port/build.sh`); the OpenXR headers are vendored, the loader
  (`libopenxr_loader.dll`, Khronos, Apache-2.0) is loaded at runtime from `out\`.
- The launcher: `dotnet build -c Release vr/launcher/GR2VR.csproj` (target .NET Framework 4.8; needs the 4.8 reference
  assemblies / developer pack). The package puts `window_icon.bmp` (the game window's icon) in its `vr\` folder; the icons come
  from `make_icon.py`.

## Known limits

- Markers attached to Kat herself can be a few degrees off when you turn your head a lot (one panel depth for all).
- The HUD is smaller while levitating (the game narrows its own view then).
- Tested on a real headset with an RTX 5090, and with the OpenXR simulator on an RTX 3080 Ti laptop.

## Credits and licence

- The Gravity Rush 2 PC port and its core: [HayatoG](https://github.com/HayatoG/gr2_pc) (GPL-2.0-or-later), shadPS4.
- 60 FPS patch: illusion; resolution patches: Criminal / gasb07 (NeoEnabler) — community patches, credited to their authors.
- OpenXR headers and loader: Khronos Group (Apache-2.0).
- VR mod: jfbobier, with Claude (Anthropic). Licence: GPL-2.0-or-later, like the port.
