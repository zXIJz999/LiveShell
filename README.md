# LiveShell

live wallpaper for the ps4 home screen. plays an mp4 behind the icons, ps5-style.

## what it is

a sprx that loads into SceShellUI as a Fusion plugin. no standalone injector, no
custom elf loader, no ptrace tricks of our own - Fusion's own plugin loader puts
it into ShellUI, same as any other Fusion plugin.

## how it loads

Fusion's PluginLoader starts the module like any sprx: `module_start` fires,
we spin up a pthread (`init`), and in that thread:

1. `Mono::Init()` opens the Mono root domain and grabs the images we need off
   it (`Sce.PlayStation.PUI.dll` / `HighLevel.UI2.dll` fallback, `app.exe`,
   etc). see `Mono.cpp`.
2. once we have the UI image, `DetourMethod` resolves
   `Sce.Vsh.ShellUI.Application.Update` through the mono method thunk and
   hooks it with `DetourManager` (`libDetour`, same detour lib every Fusion
   plugin uses).
3. the hook (`OnRender_Hook` in `prx.cpp`) runs once a frame. first few calls
   just poll for `ContentsAreaManager.Instance.m_scene` to go non-null (home
   screen UI actually built), then flips `ready` and starts calling
   `LiveShell::Tick()` every frame after that.
4. `LiveShell::Tick()` (`LiveShell.cpp`) is the wallpaper itself: builds a
   `Sce.Vsh.VideoPlayer` (or image box for gif/webp/apng) through mono,
   places it behind the icon layer, and keeps it looping. it watches
   `background.ini` and hot-reloads it every couple seconds, no restart
   needed.

no kernel work happens in this plugin at all - Fusion already escaped the
sandbox and loaded the sprx into ShellUI before any of our code runs. we are
just a Mono hook sitting in an already-privileged process.

## source layout

- `LiveShell.cpp` / `LiveShell.h` - the wallpaper: ini loading, player/widget
  setup, per-frame tick.
- `Mono.cpp` / `Mono.h` - thin Mono API wrapper (classes, objects, methods,
  properties, fields) used to drive the UI from native code.
- `prx.cpp` - module entry, the one hook that gets LiveShell running.
- `stdafx.h` / `stdafx.cpp` - common includes and the lib pragmas.

## where files live

Fusion's own PluginLoader drops this sprx into `/data/Fusion/LiveShell/`
alongside everything else Fusion loads, so that's what the paths in
`LiveShell.cpp` point at:

```
/data/Fusion/LiveShell/background.ini
/data/Fusion/LiveShell/<yourvideo>.mp4
/data/Fusion/LiveShell/liveshell_native.log   (falls back to /system_tmp if that write fails)
```

`data/Fusion/LiveShell/background.ini` in this folder is the default config
to drop in place - every setting has a comment above it.

## video rules

- **only mp4** (h264). gif/webp/apng also work for image-style wallpapers but
  aren't as smooth.
- needs to match the console's output res, 1920x1080 for 1080p, or it won't
  fill the screen.
- no audio needed.

## credits

[ZiZc3](https://github.com/ZiZc3)'s original [LiveShell](https://github.com/ZiZc3/LiveShell)
for ps5 - this is the same idea ported to run inside Fusion's ShellUI plugin
on ps4.

[osm-made](https://github.com/osm-made) for Mono research.
