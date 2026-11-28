# OUT ON PAROLE // ESP32-S3 Multiplayer Edition

An ESP32-S3 SoftAP multiplayer 3D WebGL open-world crime game inspired by and adapted from [shaydex-codes/outonparole](https://github.com/shaydex-codes/outonparole), built to run completely standalone on an **ESP32-S3-N16R8** with real-time WebSocket world synchronization and native controls for **Tablets, Phones, and PCs**.

## Features
- **Synced Open-World City:** Shared day/night cycle, synchronized traffic lights, Harbor Row docks & shoreline, Market Row shops, Downtown skyline, Sunset Terrace, Walt's Lot, Pawn Kings Gun Shop, Pay'n'Spray Respray Garage, Hospital, and Police Precinct.
- **Real-Time Multiplayer World Sync (up to 6 players):**
  - Synced player avatars (on-foot, crouching, aiming, firing, driving)
  - 18 shared city vehicles across all 10 *Out on Parole* classes (Sedan, Compact, Hatchback, Minivan, Pickup, SUV, Wagon, Offroad, Police Cruiser, Taxi) — steal, drive, honk, activate sirens, crash, or explode together
  - Server-authoritative Police AI, Wanted Stars (0–5★), Police Cruisers, and overhead Police Helicopter at 3★+
  - Shared 5-mission **Walt Storyline** (*Day Three*, *Dale's Wagon*, *Spin Cycle*, *Export Quality*, *Ray Runs*) playable solo or co-op
  - Synced shop robberies, Pawn Kings gun counter, Pay'n'Spray heat clearing, cash drops, gunfire tracers, and explosions
- **Tablet & PC Controls:**
  - **PC:** `WASD` Move/Drive, `Mouse` Aim/Camera, `LMB` Shoot/Punch, `F` Car In/Out, `Shift` Sprint, `Space` Jump/Handbrake, `R` Reload, `Q/E` or `1-4` Weapons, `C` Crouch, `H` Horn/Siren, `B` Shop/Rob/Job, `V` Camera Mode, `M` City Map, `Tab` Car Radio, plus Gamepad support.
  - **Tablet / Touch:** Dual-zone touch controls (left virtual stick + driving pedal mode, right drag-to-aim/look, ergonomic Fire/Car/Drift/Reload/Weap/Rob/Map/Cam buttons).
- **Procedural WebAudio:** Synthesized car engines, police sirens, 3 car radio stations, gunshots, explosions, cash chimes, and footsteps with zero external CDN dependencies.

## Quick Start
1. Flash onto your ESP32-S3 via **s3forge** (Desktop or Android OTG) or PlatformIO:
   ```bash
   python3 scripts/pack_web.py
   pio run -t upload
   ```
2. Connect your tablet, phone, or PC to Wi-Fi **`OUTONPAROLE-S3`** (open AP).
3. Open **`http://192.168.4.1`** in any modern browser.

## Credits
- Original game concept, city districts, missions, weapon tuning, and car classes inspired by [shaydex-codes/outonparole](https://github.com/shaydex-codes/outonparole).
