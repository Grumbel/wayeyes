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

`xdg-shell-client-protocol.h` / `xdg-shell-protocol.c` are generated at
build time by `wayland-scanner` from the `xdg-shell.xml` shipped in the
`wayland-protocols` package, so nothing protocol-generated is checked
into this repo.
