#!/bin/sh
# Builds the native library with an Android NDK (r25+). NDK=... overrides the one found here.
set -e
cd "$(dirname "$0")"
: "${NDK:=/c/Program Files/Unity/Hub/Editor/6000.0.67f1/Editor/Data/PlaybackEngines/AndroidPlayer/NDK}"
BIN=$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/bin | head -1)
CXX="$BIN/clang++"; T="--target=aarch64-linux-android32"
mkdir -p out
# A stand-in with the renamed stock library's soname, only so that ours gets it as a dependency.
echo 'int xrebp_stub;' > out/stub.cpp
"$CXX" $T -shared -nostdlib -Wl,-soname,libscene_ap0.so out/stub.cpp -o out/libscene_ap0.so
F="$EXTRA -std=c++17 -O3 -mcpu=cortex-a77 -fPIC -fvisibility=hidden -ffunction-sections -Wall -Wextra -Wno-unused-parameter -include sys/stat.h"
L="-shared -static-libstdc++ -Wl,-soname,libscene_api.so -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,-z,now -Wl,--no-as-needed -Lout -lscene_ap0 -Wl,--as-needed -llog -landroid -lEGL -lGLESv3 -ldl"
if [ "$1" = probe ]; then
  "$CXX" $T $F src/probe.cpp src/elfhook.cpp src/calib.cpp $L -o out/probe.so
  echo out/probe.so
elif [ "$1" = tool ]; then
  "$CXX" $T $F -Ithird_party/quest1 src/depth_tool.cpp src/depth.cpp src/calib.cpp src/elfhook.cpp third_party/quest1/stereo_dense.cpp -static-libstdc++ -llog -o out/depth_tool
  echo out/depth_tool
elif [ "$1" = night ]; then
  "$CXX" $T $F -Ithird_party/quest1 src/night_tool.cpp src/night.cpp src/depth.cpp src/calib.cpp src/elfhook.cpp third_party/quest1/stereo_dense.cpp -static-libstdc++ -llog -o out/night_tool
  echo out/night_tool
else
  "$CXX" $T $F -Ithird_party/quest1 src/main.cpp src/elfhook.cpp src/calib.cpp src/depth.cpp src/night.cpp src/ir_render.cpp third_party/quest1/stereo_dense.cpp $L -o out/libscene_api.so
  "$BIN/llvm-strip" --strip-unneeded out/libscene_api.so
  echo out/libscene_api.so
fi
