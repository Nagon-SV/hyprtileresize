# hyprtileresize

A small Hyprland plugin that lets you resize tiled windows by dragging their
shared border with a plain left mouse button — with **zero gaps and borders**
(`gaps_in = 0`, `gaps_out = 0`, `border_size = 0`).

## Why

Hyprland's built-in `general:resize_on_border` does not work for tiled windows
when `gaps_in = 0`: on a shared border the pointer is always inside one of the
windows, and the hit-test never treats that border as a separate grab area.
There is nothing to grab without adding gaps.

This plugin scans the active workspace for shared borders between tiled targets
(vertical and horizontal), and when you press the left mouse button without
modifiers within `±grab_area` px of a border, it starts Hyprland's regular
drag-resize (`LayoutManager::beginDragTarget`, the same path as
`SUPER+SHIFT+RMB`). The active layout algorithm (`master`, `dwindle`, etc.)
updates the window sizes, so no gaps or borders are required.

## Features

- Drag a shared border between tiled windows with **LMB, no modifiers**.
- Works with `master` (main window + stack) and other tiled layouts.
- Shows an `ew-resize` / `ns-resize` cursor when hovering over a shared border.
- Does not intercept clicks on layer surfaces (panels, menus, bars),
  floating windows, popups, or when a modifier is held:
  - `SUPER+LMB` still drags/swaps windows;
  - `SUPER+SHIFT+RMB` still resizes the standard way.
- Keeps `gaps_in = 0`, `gaps_out = 0`, `border_size = 0`.

## Requirements

- Hyprland **0.57.x** (tested on 0.57.2; the plugin uses internal Hyprland
  headers, so it has to be rebuilt after every Hyprland update).
- `g++` with C++23 support, `pkg-config`, Hyprland development headers
  (`pkg-config --cflags hyprland` must work).

## Build

```bash
./rebuild.sh
```

The script builds `hyprtileresize.so` next to `main.cpp`.

## Install and enable

1. Build the plugin (see above) and load it from your Hyprland Lua config:

```lua
hl.plugin.load("/path/to/hyprtileresize.so")

hl.config({
    plugin = {
        hyprtileresize = {
            -- Grab area on each side of a shared border, px (1..40).
            grab_area = 8,
            -- Show ew-resize / ns-resize cursor over shared borders.
            hover_cursor = true,
        },
    },
})
```

2. Reload Hyprland or run:

```bash
hyprctl plugin load /path/to/hyprtileresize.so
hyprctl reload
```

## Options

| Option | Type | Default | Range | Description |
| --- | --- | --- | --- | --- |
| `plugin:hyprtileresize:grab_area` | int | `8` | 1–40 | Grab area on each side of a shared border, px |
| `plugin:hyprtileresize:hover_cursor` | bool | `true` | — | Show `ew-resize`/`ns-resize` cursor over shared borders |

## Reloading a rebuilt plugin

`rebuild.sh` replaces the `.so` via `mv` (new inode), so an already loaded
plugin can be replaced without logging out:

```bash
hyprctl plugin unload /path/to/hyprtileresize.so
hyprctl plugin load /path/to/hyprtileresize.so
```

## Notes and limitations

- Uses private Hyprland internal APIs (no stable plugin ABI). A Hyprland update
  may break the build or require code changes.
- Fullscreen workspaces are skipped.
- The plugin does not handle gaps; it is specifically designed for gap-free
  setups.

## License

GNU General Public License v3.0 — see [LICENSE](LICENSE).
