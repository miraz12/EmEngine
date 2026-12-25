#!/usr/bin/env bash
# Launch the demo game from the repo root.
#
# The flake's glibc can be older than the one the host's graphics driver was
# built against (NixOS: /run/opengl-driver), in which case GLFW fails with
# "GLX: No GLXFBConfigs returned". Starting the binary through the host's own
# dynamic loader avoids that. Elsewhere this just runs the binary.
#
# usage: ./run.sh [Release|Debug]
cd "$(dirname "$0")" || exit 1
game="src/Game/bin/${1:-Release}/net11.0/linux-x64/publish/Game"

loader=""
if [ -x /run/current-system/sw/bin/sh ]; then
  loader=$(ldd /run/current-system/sw/bin/sh 2>/dev/null | awk '/ld-linux/ { print $1 }')
fi

if [ -n "$loader" ] && [ -x "$loader" ]; then
  exec "$loader" --library-path "$(dirname "$loader")" "$game"
fi
exec "$game"
