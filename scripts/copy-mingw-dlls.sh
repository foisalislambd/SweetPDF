#!/usr/bin/env bash
#
# Makes a MinGW build folder self-contained.
#
# windeployqt only knows about Qt, so MuPDF, Tesseract, SQLite and the GCC
# runtime have to be copied in separately. Their import tables are walked
# recursively with objdump - reading the binaries is more reliable inside MSYS2
# than asking ldd, which resolves paths through its own mount table.
#
# Usage: scripts/copy-mingw-dlls.sh <folder-with-binaries>
#
set -euo pipefail

target="${1:?usage: copy-mingw-dlls.sh <folder-with-binaries>}"
# Fail loudly on a wrong folder or a missing objdump: silently bundling
# nothing produces an installer whose program does not start.
[[ -d "$target" ]] || { echo "copy-mingw-dlls: $target is not a directory" >&2; exit 1; }
command -v objdump >/dev/null || { echo "copy-mingw-dlls: objdump not found" >&2; exit 1; }
# UCRT64 sets MINGW_PREFIX to /ucrt64. The fallback covers a shell that
# forgot to export it.
mingw_bin="${MINGW_PREFIX:-/ucrt64}/bin"

declare -A seen=()
queue=()

while IFS= read -r -d '' binary; do
    queue+=("$binary")
done < <(find "$target" -type f \( -name '*.exe' -o -name '*.dll' \) -print0)

(( ${#queue[@]} > 0 )) || { echo "copy-mingw-dlls: no .exe/.dll under $target" >&2; exit 1; }

while (( ${#queue[@]} > 0 )); do
    binary="${queue[0]}"
    queue=("${queue[@]:1}")

    while read -r dll; do
        [[ -n "$dll" ]] || continue
        # Windows DLL names are case-insensitive; Qt6Core.dll and
        # qt6core.dll are the same file and must be bundled once.
        key="${dll,,}"
        [[ -z "${seen[$key]:-}" ]] || continue
        seen["$key"]=1

        # Anything not shipped by MinGW is a system DLL and must not be bundled.
        source="$mingw_bin/$dll"
        [[ -f "$source" ]] || continue

        if [[ ! -f "$target/$dll" ]]; then
            cp "$source" "$target/"
            echo "bundled $dll"
        fi
        queue+=("$target/$dll")
    done < <(objdump -p "$binary" 2>/dev/null | awk '/DLL Name:/ { print $3 }')
done
