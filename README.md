# wayeyes

A minimal [xeyes](https://en.wikipedia.org/wiki/Xeyes) clone for native
Wayland. No toolkit — just `libwayland-client`, the `xdg-shell` protocol,
and Cairo for drawing into a `wl_shm` buffer.

## Why the eyes only track the pointer inside the window

Unlike X11, Wayland has no API for clients to query the global cursor
position, and clients only receive pointer motion events while the
cursor is over one of their own surfaces. So `wayeyes`'s pupils track
the mouse while it's hovering over the window, and look straight ahead
otherwise. This is a Wayland design/security property (no app should be
able to spy on where you're pointing elsewhere on the screen), not a bug.

## Touchscreens

Wayland treats touch as a separate device class from mice: a
touch-only display sends `wl_touch` events, never `wl_pointer` ones.
`wayeyes` binds and listens to both, so a finger on the screen tracks
the eyes exactly like hovering a mouse would. Only the first
simultaneous touch point is tracked (extra fingers are ignored so the
eyes don't jump between them), and lifting the finger returns the eyes
to looking straight ahead, same as the mouse leaving the window.

## Controls

The window is intentionally borderless (no titlebar), so:

| Action                  | Effect                                  |
|--------------------------|------------------------------------------|
| Left-click + drag        | Move the window (interactive xdg move)  |
| Right-click               | Close the window                        |
| Escape                    | Close the window                        |

Left-click triggers a standard `xdg_toplevel.move` request, handing the
drag off to the compositor — the same mechanism GTK/Qt client-side
decorations use when you drag a titlebar. The Escape handler reads raw
evdev keycodes directly (no `libxkbcommon` dependency) since Escape's
physical scancode is the same across virtually every keyboard layout.

## `-f` / `--fullscreen`

```sh
./wayeyes --fullscreen
```

Requests a real fullscreen `xdg_toplevel` via the standard
`xdg_toplevel.set_fullscreen` request (no layer-shell trickery — this
works on GNOME too, not just wlroots compositors). The drawn eyes stay
at their normal small size and are centered on the screen; everything
else stays fully transparent, same as windowed mode.

A side effect worth knowing: because the *surface* now covers the whole
output, ordinary `wl_pointer` motion events cover the whole screen too —
so the eyes end up tracking the cursor anywhere on screen, not just
within a small window. This is standard fullscreen-app behavior (like a
game or video player owning input while fullscreen), not a background
overlay hack, so other windows are inaccessible until you exit. Escape
or right-click closes it as usual.

If you'd rather have a non-blocking version that lets clicks pass
through to whatever's behind it (at the cost of the eyes only reacting
near their own small, centered area instead of the whole screen), that's
a separate trade-off involving `wl_surface_set_input_region` — ask if
you want that variant instead.

## Building

### With CMake

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/wayeyes
```

Build dependencies: `cmake`, `pkg-config`, `wayland-scanner` (from
`wayland`/`libwayland-bin`), development headers for `wayland-client`,
`wayland-protocols` (just the XML, no headers needed), and `cairo`.

On Debian/Ubuntu:

```sh
sudo apt install build-essential cmake pkg-config libwayland-dev wayland-protocols libcairo2-dev
```

### With Nix

```sh
nix build
./result/bin/wayeyes

# or run directly without installing:
nix run
```

A `devShell` is also provided (`nix develop`) with the build tools plus
`weston`, handy for testing in a headless nested compositor:

```sh
weston --backend=headless-backend.so --socket=wayland-test &
WAYLAND_DISPLAY=wayland-test ./build/wayeyes
```

## How it works

- Connects to the compositor and binds `wl_compositor`, `wl_shm`,
  `xdg_wm_base`, and `wl_seat`.
- Creates an `xdg_toplevel` window and performs the standard
  `xdg_surface` configure/ack handshake before ever attaching a buffer.
- Double-buffers over `wl_shm`: each frame picks a free buffer, draws
  into it directly with Cairo (`cairo_image_surface_create_for_data`),
  then attaches/damages/commits it. Buffers are reused once the
  compositor sends `wl_buffer.release`.
- Pupils are recomputed and the surface is redrawn on every
  `wl_pointer.motion`/`enter`/`leave` event and whenever the toplevel
  is resized — there's no timer or animation loop, it's purely
  event-driven.
- The window background is fully transparent: each frame clears the
  `ARGB32` buffer to alpha 0 (with `CAIRO_OPERATOR_SOURCE`, since
  painting alpha 0 under the default OVER operator is a no-op and
  wouldn't actually erase the previous frame) before drawing the
  opaque eye shapes on top. The surface never sets an opaque region,
  so the compositor alpha-blends the whole thing against whatever is
  behind the window.

  **Caveat:** some compositors (notably GNOME/Mutter) draw their own
  server-side decoration frame around toplevels that don't negotiate
  client-side decorations, which will show up as an opaque box around
  the transparent eyes. wlroots-based compositors (sway, Hyprland,
  river, ...) don't do this by default, so the window will look exactly
  like the eyes with nothing else. If you want decoration-free
  transparency everywhere, the next step would be requesting client-
  side mode via the `xdg-decoration` protocol — happy to add that if
  you run into it.

`xdg-shell-client-protocol.h` / `xdg-shell-protocol.c` are generated at
build time by `wayland-scanner` from the `xdg-shell.xml` shipped in the
`wayland-protocols` package, so nothing protocol-generated is checked
into this repo.
