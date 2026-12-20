# libcod1

A native, 64-bit engine for Call of Duty (2003) multiplayer, written from scratch in C on SDL3
(Vulkan renderer). It plays on stock MP 1.1 servers and hosts games for stock 1.1 clients:
movement, collision and gameplay match the original exactly, checked against it by the test suite.

Work in progress.

## Playing

You need your own copy of Call of Duty: a retail install patched to 1.1, or a 1.5 one (Steam,
GOG: it plays as 1.1). No game data is included here.

Put the executable in the game folder, next to `main/`, and start it:

- Linux: `libcod1` (client), `libcod1_ded` (dedicated server), for any x86-64 distribution
  from the last several years.
- Windows: `libcod1.exe`, `libcod1_ded.exe`.

A Vulkan-capable GPU is required. If the game folder isn't writable, configs and downloads go
to the user's data folder (`~/.local/share/libcod1`, `%APPDATA%\libcod1`).

## Building

- `make linux`: self-contained Linux builds in `build/linux/` (in podman, AlmaLinux 8).
- `make win`: Windows builds in `build/win/` (MinGW cross compiler, static SDL3).
- `make`: development builds against the system's SDL3, plus `libcod1-loader`, which runs the
  original Windows binaries on Linux for comparison (32-bit).

The tests (`make test`, `make conformance`) need a game install and compare our engine with the
original.

## License

GNU Affero General Public License v3.0 or later (see `LICENSE`). Call of Duty is a trademark of
Activision; this project is not affiliated with or endorsed by Activision.
