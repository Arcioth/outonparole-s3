# Out on Parole // Real C + raylib WebAssembly Port for ESP32-S3 (Multiplayer)

A genuine **WebAssembly + WebGL2 + WebAudio port** of [shaydex-codes/outonparole](https://github.com/shaydex-codes/outonparole) compiled with **Emscripten + raylib 5.5 (`PLATFORM_WEB` / GLES3)** and hosted directly on an **ESP32-S3-N16R8** with real-time WebSocket multiplayer world synchronization and native **Tablet + PC** controls.

## What's Inside
- **`port/`**: The ported C codebase of `shaydex-codes/outonparole` (`world.c`, `car.c`, `render.c`, `combat.c`, `cops.c`, `ped.c`, `ped_anim.c`, `hud.c`, `audio.c`, `fx.c`, `jobs.c`, `missions.c`, `camera.c`, `pack.c`, `vorbis.c`, `out.c`, `main.c`) plus:
  - **`port/src/net.c` & `port/src/net.h`**: Real-time C multiplayer sync rendering remote players with `outonparole`'s skinned characters, animations, vehicles, sirens, gunshots/tracers, explosions, radar blips, name tags, and synchronized world clock + traffic lights.
  - **`port/src/out.c`**: Single-threaded Emscripten WebAudio mixer streaming `audio.c`'s 44.1 kHz stereo output (all 64 original `.ogg` SFX & voices + synthesized car engines, sirens, skids, horns, and ambience).
  - **`port/web/index.html`**: Responsive Tablet/Phone multi-touch overlay + PC Pointer Lock & Gamepad shell bridged directly into `outonparole`'s native `Input` struct.
  - **`port/tools/gen_assets.py`**: Builds `build/assets.c` in `src/pack.c`'s exact LZMA format when raw third-party Blender packs are not present.
- **`src/main.cpp`**: ESP32-S3 SoftAP (`OUTONPAROLE-S3 @ http://192.168.4.1`) serving the gzipped WebAssembly engine (~547 KB total) from PROGMEM alongside the `/ws` WebSocket multiplayer relay & world clock timekeeper.

## Rebuild From Source
```bash
# 1. Build WebAssembly port (requires Emscripten + python3 numpy)
./port/build_wasm.sh

# 2. Pack gzipped WASM/JS/HTML into ESP32-S3 PROGMEM and build firmware
python3 scripts/pack_web.py
pio run -t upload
```

## Credits
- Original open-world crime game in C and raylib: [shaydex-codes/outonparole](https://github.com/shaydex-codes/outonparole).
