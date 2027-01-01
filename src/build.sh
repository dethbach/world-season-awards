#!/bin/bash
# Builds seasonawards_ui.dll. Needs Python and the Zig compiler:  pip install ziglang
set -e
cd "$(dirname "$0")"
python3 -m ziglang c++ -target x86_64-windows-gnu -shared -O2 -s -std=c++17 -DNDEBUG -fno-sanitize=undefined \
  -Iimgui -Iimgui/backends -I. seasonawards_ui.cpp \
  imgui/imgui.cpp imgui/imgui_draw.cpp imgui/imgui_tables.cpp imgui/imgui_widgets.cpp \
  imgui/backends/imgui_impl_win32.cpp imgui/backends/imgui_impl_dx11.cpp \
  -o seasonawards_ui.dll -ld3d11 -ldxgi -ld3dcompiler_47 -ldwmapi -lgdi32 -luser32 -lshell32 -lpsapi
