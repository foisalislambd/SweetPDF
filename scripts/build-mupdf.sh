#!/bin/sh
# Builds MuPDF 1.28.6 into mupdf/install so SweetPDF links the current release
# instead of an older copy from the distribution. Uses the git checkout in
# mupdf/ when it is already there, and clones it otherwise. That directory is
# gitignored.
#
# 1.28.6's own change is the vendored brotli 1.2.1. This script builds with
# USE_SYSTEM_LIBS, so the brotli you link is the system one. The pin is still
# the release SweetPDF is tested against.
set -eu

version=1.28.6
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
repo="$root/mupdf"
src="$repo/release-${version}"
prefix="$repo/install"
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
case "$jobs" in
    ''|*[!0-9]*|0) jobs=4 ;;
esac

if [ ! -d "$repo/.git" ]; then
    git clone --branch "$version" --depth 1 https://github.com/ArtifexSoftware/mupdf.git "$repo"
fi

if ! git -C "$repo" rev-parse -q --verify "refs/tags/${version}" >/dev/null; then
    git -C "$repo" fetch --depth 1 origin "tag" "$version"
fi

if [ ! -f "$src/Makefile" ]; then
    if [ -e "$src" ]; then
        echo "build-mupdf: $src exists but is not a MuPDF checkout; remove it and retry" >&2
        exit 1
    fi
    git -C "$repo" worktree add --detach "$src" "$version"
fi

if [ ! -f "$src/thirdparty/freetype/include/freetype.h" ] \
    && [ ! -f "$src/thirdparty/freetype/include/freetype/freetype.h" ]; then
    git -C "$src" submodule update --init --recursive
fi

echo "Building MuPDF ${version}..."
# System codecs, so the static archive does not ship its own libjpeg and fight
# the copy Leptonica was built against.
make -C "$src" -j"$jobs" build=release USE_SYSTEM_LIBS=yes libs
make -C "$src" build=release USE_SYSTEM_LIBS=yes prefix="$prefix" install-libs
echo "Installed MuPDF ${version} to ${prefix}"
