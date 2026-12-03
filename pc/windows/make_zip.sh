#!/bin/bash
# Builds dist/Xenosaga-PC-<commit>-windows.zip: the launcher (Xenosaga.exe),
# the game (xenosaga-game.exe, once the Windows game build exists:
# GAME_EXE=path), the 32-bit SDL2.dll both use, a 64-bit ffmpeg/ffprobe for
# movies and the first-run conversion, and the licenses. No game data.
#
#   SDL2_MINGW=<SDL2-devel-2.x.y-mingw folder> FFMPEG_WIN=<ffmpeg win64 build folder> pc/windows/make_zip.sh
#
# Both default to the copies under build-win/sdk/ (see pc/windows/README.md).
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$PWD"
SDL2_MINGW="${SDL2_MINGW:-$(ls -d "$ROOT"/build-win/sdk/sdl2/SDL2-2.* 2>/dev/null | tail -1)}"
FFMPEG_WIN="${FFMPEG_WIN:-$(ls -d "$ROOT"/build-win/sdk/ffmpeg/ffmpeg-*-win64-gpl* 2>/dev/null | grep -v '\.zip$' | tail -1)}"
GAME_EXE="${GAME_EXE:-build-win/xenosaga-game.exe}"
VER="$(git rev-parse --short HEAD)"
PKG="$ROOT/build-win/Xenosaga-PC"
OUT="$ROOT/dist"

[ -d "$SDL2_MINGW" ] || { echo "SDL2_MINGW: SDL2 MinGW package folder not found" >&2; exit 1; }
[ -x "$FFMPEG_WIN/bin/ffmpeg.exe" ] || [ -f "$FFMPEG_WIN/bin/ffmpeg.exe" ] || { echo "FFMPEG_WIN: no bin/ffmpeg.exe" >&2; exit 1; }
TARGET=win32 SDL2_MINGW="$SDL2_MINGW" pc/launcher/build.sh >/dev/null

rm -rf "$PKG"
mkdir -p "$PKG/licenses" "$OUT"
cp build-win/launcher/xenosaga-launcher.exe "$PKG/Xenosaga.exe"
i686-w64-mingw32-strip "$PKG/Xenosaga.exe"
cp "$SDL2_MINGW/i686-w64-mingw32/bin/SDL2.dll" "$PKG/"
cp "$FFMPEG_WIN/bin/ffmpeg.exe" "$FFMPEG_WIN/bin/ffprobe.exe" "$PKG/"
if [ -f "$GAME_EXE" ]; then
    # The zip gets a stripped game exe. The unstripped one (DWARF, for
    # symbolizing crash backtraces with i686-w64-mingw32-addr2line -e) stays
    # beside the zip as Xenosaga-PC-<commit>-windows-game-debug.exe.
    cp "$GAME_EXE" "$PKG/xenosaga-game.exe"
    i686-w64-mingw32-strip "$PKG/xenosaga-game.exe"
    cp "$GAME_EXE" "$OUT/Xenosaga-PC-$VER-windows-game-debug.exe"
else
    echo "note: no $GAME_EXE yet: the launcher is packaged alone" >&2
fi
cp "$SDL2_MINGW/LICENSE.txt" "$PKG/licenses/SDL2.txt"
cp "$FFMPEG_WIN/LICENSE.txt" "$PKG/licenses/ffmpeg.txt" 2>/dev/null || true
# Noto Sans, the launcher's font: Arch's noto-fonts, or Debian/Ubuntu's fonts-noto-core
cp /usr/share/licenses/noto-fonts/LICENSE "$PKG/licenses/NotoSans.txt" 2>/dev/null ||
    cp /usr/share/doc/fonts-noto-core/copyright "$PKG/licenses/NotoSans.txt" 2>/dev/null || true
cat > "$PKG/README.txt" <<'EOF'
Xenosaga Episode I - PC port (Windows)
======================================

Start Xenosaga.exe (or add it to Steam as a non-Steam game). It works with a
controller, the keyboard or the mouse.

The first time it asks for an image (.iso) of your own Xenosaga Episode I
(USA) disc, then converts the disc's movies and music into the "mods" folder
here (a few minutes, about 6 GB). Launch unlocks when that is done; your
settings are remembered.

Folders made next to this file:
  mods\Original      the converted movies (MP4) and music (Ogg)
  mods\Replacements  your own replacement movies, music and HD textures
                     (see mods\README.txt)
  user\              settings, controller.txt and logs (convert.log)
  user\memcard0\     saves (memory card 1)

If this folder is not writable (for example under Program Files), user\
moves to %LOCALAPPDATA%\xenosaga-pc (settings to %APPDATA%\xenosaga-pc) and
mods\ to %LOCALAPPDATA%\xenosaga-pc\mods.

In the game: F11 or Alt+Enter = fullscreen on/off.
EOF
rm -f "$OUT/Xenosaga-PC-$VER-windows.zip"
(cd "$ROOT/build-win" && zip -qr9 "$OUT/Xenosaga-PC-$VER-windows.zip" Xenosaga-PC)
ls -la "$OUT/Xenosaga-PC-$VER-windows.zip"
