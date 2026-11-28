#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p raw build/web build/rl-web
if [ ! -d raw/raylib ]; then
  git clone --depth 1 --branch 5.5 https://github.com/raysan5/raylib.git raw/raylib
fi
python3 tools/pack_sfx.py
python3 tools/gen_assets.py

RL=raw/raylib/src
RL_FLAGS="-Os -DPLATFORM_WEB -DGRAPHICS_API_OPENGL_ES3 -DSUPPORT_FILEFORMAT_PNG -I$RL"
for f in rcore rshapes rtextures rtext rmodels utils; do
  [ -f "build/rl-web/$f.o" ] || emcc $RL_FLAGS -c "$RL/$f.c" -o "build/rl-web/$f.o"
done
emar rcs build/rl-web/libraylib.a build/rl-web/*.o

emcc -Os -std=gnu11 -Wall -Wno-missing-field-initializers -Wno-unused-parameter -Wno-unused-function \
  -Isrc -I$RL \
  src/audio.c src/camera.c src/car.c src/combat.c src/cops.c src/debug.c \
  src/fx.c src/hud.c src/jobs.c src/main.c src/missions.c src/net.c \
  src/out.c src/pack.c src/ped.c src/ped_anim.c src/render.c src/vorbis.c src/world.c \
  build/assets.c build/sfx.c build/rl-web/libraylib.a \
  -sUSE_GLFW=3 -sUSE_WEBGL2=1 -sFULL_ES3=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=67108864 \
  -sEXPORTED_RUNTIME_METHODS='["ccall","cwrap","UTF8ToString","stringToUTF8","lengthBytesUTF8","HEAPF32"]' \
  -sEXPORTED_FUNCTIONS='["_main","_out_web_pull","_web_touch_move","_web_touch_look","_web_touch_btn","_web_resize","_web_in_car","_net_set_self_id","_net_set_name","_net_rx_peer","_net_rx_leave","_net_rx_world","_net_rx_shot","_net_rx_boom","_net_rx_msg"]' \
  -o build/web/outonparole.js
cp web/index.html build/web/index.html
echo "Built port/build/web/{index.html,outonparole.js,outonparole.wasm}"
