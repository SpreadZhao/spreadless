# dwl

## Patch ownership

| Group | Patch | Responsibility |
| --- | --- | --- |
| `01-bar` | `bar/status-bar` | Per-output bar rendering (`drwl.h`), fonts, padding, click targets and bounded newline status reader |
| `01-bar` | `bar/barcolors` | Status text `^fg(RRGGBB)` and `^bg(RRGGBB)` color markup |
| `01-bar` | `bar/usable-area` | Bar geometry refresh before arranging layers and client usable areas |
| `01-bar` | `bar/scene-cleanup` | Scene output teardown before destroying monitor layers and bar buffers |
| `02-window` | `window/dragmfact` | Drag the master divider in `tile` (50% default master width) |
| `02-window` | `window/cycle-layout` | Layout cycling across non-null layouts |
| `02-window` | `window/float-rules` | Application matching and monitor-relative floating window geometry |
| `02-window` | `window/focus` | Focus policy (`sloppyfocus = 0`) and focus retention when moving clients across outputs |
| `02-window` | `window/border` | Focused, unfocused and fullscreen border widths with fixed client content size |
| `02-window` | `window/btrtile` | Binary split layout and pointer resizing of adjacent tiles |
| `03-input` | `input/numlock` | NumLock activation on keyboard initialization |
| `03-input` | `input/pointer-config` | Separate touchpad and mouse libinput natural-scrolling and acceleration settings |
| `03-input` | `input/scroll-factor` | Touchpad finger scroll delta scaling (`touchpad_scroll_factor`) |
| `03-input` | `input/primary-selection` | Primary-selection toggle (`enable_primary_selection`) |
| `03-input` | `input/cursor-size` | Configurable XCursor size (`cursor_size`) |
| `03-input` | `input/tablet` | Tablet-v2 pen input, pointer emulation, cursor shapes and `TabletRule` output mapping |
| `03-input` | `input/pinch-zoom` | Two-finger pinch events for zoom in Wayland clients |
| `04-monitor` | `monitor/restore-monitor` | Window output ownership and restoration of tags and floating geometry after output reconnection |
| `04-monitor` | `monitor/cascade-restore` | Preservation of original output ownership and saved geometry across cascading disconnections |
| `04-monitor` | `monitor/output-move` | Floating and saved window geometry offset updates when an active output moves in the layout |
| `04-monitor` | `monitor/power-wake` | Preferred-mode recovery and automatic wake of asleep outputs on input or session unlock |
| `05-control` | `control/placement` | Tag snapshots and hidden placement for a supplied Wayland connection |
| `05-control` | `control/transient-seat` | Transient seats and window-relative virtual input |
| `06-session` | `session/external-display` | Set `DISPLAY` for an external X11 server after wlroots selects the backend |

Feature patches add any required defaults to `config.def.h` so every commit in
the queue compiles standalone.

## Packaging

dwl uses a standalone Nix derivation with wlroots 0.20 and optional XWayland
support. Queue checks always compile with XWayland enabled. `nix/lib/dwl-config.nix`
renders a complete `config.h` copied into the source tree during `preBuild`.
Home Manager options are under `wayland.windowManager.dwl`.

## Configuration and behavior

The Home Manager module installs `wayland.windowManager.dwl.finalPackage`.
`package` selects the base derivation. `finalPackage` is that package with the
generated `config.h` and `xwayland.enable` applied. XWayland is enabled by
default. The caller supplies the login entry, session lifecycle and status
producer, and uses `systemd.variables` to import session variables into systemd
and D-Bus.

If the session launcher starts an external X11 server, set `xwayland.enable`
to `false` and `externalX11Display` to the display name, such as `:0`. dwl
sets `DISPLAY` in `run()` at the same point as notchoc's
[setupenv patch](https://codeberg.org/dwl/dwl-patches/src/branch/main/patches/setupenv)
so the startup command and key bindings inherit `DISPLAY` without affecting
wlroots backend selection.

`nix/lib/dwl-config.nix` defines options for all `config.h` fields:
- Appearance and bar: `sloppyfocus`, `bypassSurfaceVisibility`, `borderpx`,
  `unfocusedBorderpx`, `snap`, `cursorSize`, `enablePrimarySelection`, `showbar`,
  `topbar`, `barHpad`, `statusRpad`, `fonts`, `rootcolor`, `fullscreenBg`,
  `colors.{norm,sel,urg}.{fg,bg,border}`, `tags` and `logLevel`.
- Window, layout and monitor rules: `rules` (matching `appId` and `title`,
  with `tags`, `isFloating`, `monitor`, `floatW`, `floatH` and `floatY`),
  `layouts` and `monrules`.
- Input devices: `xkbRules`, `repeatRate`, `repeatDelay`, `numlockOn`,
  `touchpad` (`scrollFactor`, `tapToClick`, `tapAndDrag`, `dragLock`,
  `naturalScrolling`, `disableWhileTyping`, `leftHanded`,
  `middleButtonEmulation`, `scrollMethod`, `clickMethod`, `sendEventsMode`,
  `accelProfile`, `accelSpeed` and `buttonMap`), `mouse` (`naturalScrolling`,
  `accelProfile` and `accelSpeed`) and `tabletRules` (`{ name, output }` pairs).
- Bindings: `modkey`, `binds`, `buttons` and `axes`.

`binds` maps `"mod, keysym"` attribute names (for example,
`"MODKEY, XKB_KEY_Return"` or `"0, XKB_KEY_XF86AudioMute"`) to `"func, arg"` C
initializers (such as `''spawn, SHCMD("fuzzel")''` or `"focusstack, {.i = +1}"`),
emitting `{ ${key}, ${action} },` entries in `keys[]`. `buttons` takes
`"mod, button, func, arg, click"` strings for `buttons[]`, and `axes` takes
`"mod, dir, func, arg"` strings for `axes[]` (or emits `{0},` when empty). Direct
package overrides accept `settings` or a complete `config.h` through `conf`.

## Window control

The dwl package builds `tools/dwlctl.c` against the compositor's
`dwl-control-v1.xml`. Use `lswt --json` for window identifiers and titles,
`grim -T ID FILE` for capture, and `wlr-randr --json` for output geometry.

- `dwlctl state` prints output and window records. Tag values are decimal
  bitmasks. Bit 0 represents tag 1. Match window identifiers to `lswt`.
- `dwlctl spawn PROGRAM [ARGS...]` passes a Wayland connection to a new
  process and prints its first mapped window ID. The client chooses a hidden
  tag with the fewest windows across all outputs. If every tag is visible,
  the command exits without starting the program.
  Use a native Wayland process that consumes `WAYLAND_SOCKET`. Launchers
  that reuse an existing application may bypass placement.
- `dwlctl key ID -- TEXT` and `dwlctl key ID -M ctrl -k s -m ctrl` run
  `wtype` on the target's seat. `dwlctl xkey ID [-M MOD] [-m MOD] [-k KEY]... [-- TEXT...]`
  sends key events directly over `zwp_virtual_keyboard_v1` with the default
  XKB/evdev keymap. Use `xkey` for X11 windows through `xwayland-satellite`,
  which ignores `wtype`'s custom keymap. It exits with an error before typing
  if a character or keysym is missing from the keymap. `dwlctl pointer ID X Y click`
  and `dwlctl pointer ID X Y scroll 5` use `wlrctl`. Coordinates are relative
  to the target surface in logical units. `wtype` and `wlrctl` must be on the
  caller's `PATH`.

Applications started with `dwlctl spawn` keep a private seat for the lifetime
of their Wayland connection. For other native Wayland windows, `dwlctl`
creates a temporary seat through `ext-transient-seat-v1` for each input
command. The application must bind the new seat to receive input. Helper
events bypass dwl's primary cursor and bindings. XWayland windows do not
support isolated input.

## Tiled resizing

By default, `Mod+Space` cycles through `tile`, `monocle` and `btrtile` (`|w|`).
Hold Mod and drag with the right mouse button to resize a window. In `tile`,
this adjusts the width of the master area. In `btrtile`, start the drag inside
a window near the divider you want to move. Both layouts keep the window tiled.
In `monocle`, the tile fills the usable area even during a right-button drag.
The same gesture resizes a floating window freely. Hold Mod and click the
middle mouse button to toggle floating.

In `btrtile`, a new window splits the most recently focused visible tile.
Wide tiles split left and right, tall tiles split top and bottom, and the new
window takes the side closest to the pointer.

The mouse bindings adapt Palanix's
[dragmfact](https://codeberg.org/dwl/dwl-patches/src/branch/main/patches/dragmfact)
and julmajustus's
[btrtile](https://codeberg.org/dwl/dwl-patches/src/branch/main/patches/btrtile)
patches for dwl 0.9.

## Output reconnection

Windows remember their output by connector name, such as `DP-1`. If an output
disconnects, its windows move to an available output and return when the original
output is enabled again. Windows keep their tags, and the output's selected tag
view is restored. Floating windows retain their size and position relative to the
output as output profiles move it. Keyboard and mouse moves update the window's
remembered output.

This implementation adapts the community
[restore-monitor patch](https://codeberg.org/dwl/dwl-patches/src/branch/main/patches/restore-monitor)
by Eldar Yusupov and 6z7y to dwl 0.9 and wlroots 0.20. Outputs disabled through
`wlr-output-power-management-v1` wake on keyboard press, pointer button press,
scroll, motion, tablet activity or session unlock, and reapply their preferred
mode if the current mode was cleared while asleep.

## Status bar

The caller sends newline-delimited status text to standard input, for example
with `slstatus -s`. Every output shows the latest complete line. Each
line can contain up to 1023 bytes, including markup but excluding the newline.
Overlong lines are discarded and the previous status is preserved.
The startup command receives no status information; it starts with standard
input closed.

The bar supports the community
[barcolors syntax](https://codeberg.org/dwl/dwl-patches/src/branch/main/patches/barcolors)
by Kerberoge. `^fg(RRGGBB)` sets the foreground and `^bg(RRGGBB)` sets the
background. Colors use six hexadecimal digits without a `#` prefix. `^fg()` and
`^bg()` restore `colors.norm.fg` and `colors.norm.bg`, respectively. Invalid
markers appear as ordinary text. Markup applies only to status text and does not
contribute to its width or click area.

```text
^fg(ffc66d)23^fg(3181a7)41^fg()
```

## Tablet configuration

`tabletRules` is a list of `{ name, output }` mappings. Rules match the exact
input device name. The full tablet area maps to the named output. If no rule
matches, or the named output is absent from the layout, the tablet maps to the
whole layout. The compositor sends pen pressure and tilt through tablet-v2 and
emulates pointer input for clients without tablet support. Tablet pad shortcuts
can use keyboard events through input-remapper.

This implementation adapts the community
[tablet-input patch](https://codeberg.org/dwl/dwl-patches/src/branch/main/patches/tablet-input)
to dwl 0.9 and wlroots 0.20.
