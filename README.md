# Claw Web

**[Play here](https://arthurboss.github.io/claw-web/)** - the classic Claw platformer in your web browser (requires uploading CLAW.REZ).

> **⚠️ URL Changed:** Previously at `/captain-claw-web/` and `/WASM-OpenClaw/`. Old bookmarks redirect. Your `CLAW.REZ` and saves migrate automatically.

| Main Menu | Level 1 Gameplay (in ultra widescreen) |
|-----------|------------------|
| ![Game Menu](docs/screenshots/game-menu.jpeg) | ![Level 1 Gameplay](docs/screenshots/gameplay-level1.jpeg) |

- Supports wide, ultra, and super widescreen resolutions
- Supports gamepad with vibration/rumble
- Supports save game progress
- HDR rendering on WebGPU, with highlights that go brighter than SDR white on HDR displays

## HDR Rendering (WebGPU)

The default renderer is WebGPU. It draws the game as before, then a final pass writes to an extended-range `rgba16float` canvas. Fire, explosions, gold and magic effects are pushed past SDL white and get a soft glow, so they read brighter on HDR displays. Text is only partly boosted so menus stay readable. On SDR displays the extra range is tone-mapped down.

- Needs a Chromium-based browser with WebGPU HDR canvas support and an HDR-capable display to see the effect
- The source art is 8-bit SDR, so the highlights are an authored enhancement, not native HDR content
- `?hdr=0` turns the boost off, `?renderer=sdl` switches to the SDL/WebGL2 path, and `?hdrui=0` hides the live tuning sliders (shown by default)

See [HDR rendering](docs/HDR.md) for the pipeline and tuning reference.

## Disclaimer

> **Unofficial fan project based on [OpenClaw](https://github.com/pjasicek/OpenClaw) by pjasicek:**
 Not affiliated with or endorsed by the rights holders. Captain Claw is a trademark of Monolith Productions / Warner Bros. This project ships no game content - you supply your own `CLAW.REZ` from a copy of the game you own.

## Quick Start

### Requirements

- **Browser:** Chrome 105+ / Firefox 121+ / Safari 16.4+ / Edge 105+
- **Storage:** ~120MB free space in browser
- **CLAW.REZ:** Original game assets from Captain Claw (1997) — you must own the game

### Running the Game

1. **Clone or download the repository:**

   ```bash
   git clone https://github.com/arthurboss/claw-web.git
   cd claw-web
   ```

2. **Build the game:**

   ```bash
   source ./emsdk/emsdk_env.sh
   yarn install
   ./build_wasm.sh
   ```

3. **Start the dev server:**

   ```bash
   yarn dev
   ```

   The server starts on `http://localhost:5173/`

4. **Open in your web browser:**

   Visit: `http://localhost:5173/`

5. **First time only:** Upload your CLAW.REZ file when prompted

6. **Play!** The game loads in 2-3 seconds

## Controls

### Keyboard

| Action | Keys |
|--------|------|
| Move | Arrow keys or WASD |
| Jump | Space |
| Attack (Sword) | Left Ctrl |
| Fire (Ranged) | Left Alt |
| Change Weapon | Left Shift or E |
| Pause | Escape |

The game captures keyboard input to prevent browser and OS shortcuts (like Ctrl+C, Alt+Tab) from interfering with gameplay. ESC is also captured in fullscreen mode (Chrome/Edge only).

**macOS Note:** Ctrl + Arrow keys trigger Spaces navigation at the system level and cannot be blocked by the browser. To disable: System Settings → Keyboard → Keyboard Shortcuts → Mission Control → uncheck "Move left/right a space".

### Gamepad

Xbox, PlayStation, and most standard controllers supported. See [Gamepad Support](docs/player/GAMEPAD.md) for button mapping and vibration feedback.

## Features

- **Fast Loading:** 48MB download, levels load as you play
- **One-Time Setup:** Upload CLAW.REZ once, play forever
- **Full Game:** All 14 levels with original graphics and audio
- **Gamepad Support:** Controller input with vibration feedback
- **Save System:** Progress saved in browser storage

## Troubleshooting

Having issues? See [Troubleshooting Guide](docs/player/TROUBLESHOOTING.md).

## For Developers

See [docs/developer/](docs/developer/) for technical documentation:

- [Building](docs/developer/BUILDING.md) - Compiling from source
- [Architecture](docs/developer/ARCHITECTURE.md) - Lazy-loading and resource management

## License

GNU GPL v3 - See LICENSE file

Original game assets (CLAW.REZ) remain copyright Monolith Productions.

## Credits

- **Original Game:** Monolith Productions (1997)
- **OpenClaw base project:** [Petr Jašíček](https://github.com/pjasicek/)
- **This web-focused version:** [Arthur Boss](https://github.com/arthurboss)

---
