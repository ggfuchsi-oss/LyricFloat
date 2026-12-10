#!/bin/sh
# Cross-build LyricFloat.dll for BakkesMod with clang-cl + lld-link + xwin (MSVC CRT/SDK).
set -e
H=$(cd "$(dirname "$0")" && pwd); X=$H/xwin; S=$X/sdk/include
mkdir -p "$H/out"
nice -n 19 clang-cl --target=x86_64-pc-windows-msvc -fuse-ld=lld-link /LD /std:c++17 /EHsc /O2 /MD /DNDEBUG \
  -Wno-microsoft -Wno-pragma-pack -Wno-ignored-pragmas -Wno-unknown-pragmas \
  /imsvc "$X/crt/include" /imsvc "$S/ucrt" /imsvc "$S/um" /imsvc "$S/shared" \
  /clang:-fmacro-prefix-map="$H/plugin/"= -I "$H/sdk/include" -I "$H/sdk" -I "$H/sdk/imgui" "$H/plugin/LyricFloat.cpp" "$H/sdk/imgui/imgui.cpp" "$H/sdk/imgui/imgui_draw.cpp" "$H/sdk/imgui/imgui_widgets.cpp" /Fo"$H/out/" /Fe"$H/out/LyricFloat.dll" \
  /link /LIBPATH:"$X/crt/lib/x86_64" /LIBPATH:"$X/sdk/lib/um/x86_64" /LIBPATH:"$X/sdk/lib/ucrt/x86_64" "$H/sdk/lib/pluginsdk.lib"
