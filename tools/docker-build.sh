#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Builds the menu (menu/out/nx2-flow.nro) and the service stand-in it puts in games (standin/build/subsdk) in Docker,
# with no devkitPro on the computer:
#   tools/docker-build.sh                 build
#   tools/docker-build.sh clean           make clean, then build
#   NX_FTP=192.168.1.136:1337 tools/docker-build.sh send
#                                         build, then send them to the console by FTP: the .nro to /switch/nx2-flow/,
#                                         the stand-in to /nx2-flow/standin.nso (the one there kept as standin.nso.bak)
#
# The toolchain is ounce-devkit's image (devkitA64 + libounce + ouncevk + libkaihen, from the signed [ounce] pacman
# repository): made once from https://github.com/ouncebrew/ounce-devkit when there is no `ounce-devkit` image yet. Its base,
# devkitPro's image, is x86-64: on an ARM Mac Docker runs it emulated (OrbStack or Docker Desktop with Rosetta).
# Any other arguments are given to make (e.g. `tools/docker-build.sh -j4`).
set -eu

IMAGE="${OUNCE_DEVKIT_IMAGE:-ounce-devkit}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

if ! docker info >/dev/null 2>&1; then
    echo "docker-build: Docker isn't running (start OrbStack or Docker Desktop)" >&2
    exit 1
fi

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    echo "docker-build: no $IMAGE image: making it from github.com/ouncebrew/ounce-devkit"
    work="$(mktemp -d)"
    trap 'rm -rf "$work"' EXIT
    git clone --depth 1 https://github.com/ouncebrew/ounce-devkit.git "$work/ounce-devkit"
    docker build --platform linux/amd64 -t "$IMAGE" "$work/ounce-devkit"
fi

send=0
clean=0
for a in "$@"; do
    case "$a" in
    send) send=1 ;;
    clean) clean=1 ;;
    esac
done
make_args=""
for a in "$@"; do
    case "$a" in
    send | clean) ;;
    *) make_args="$make_args $a" ;;
    esac
done

# (as the computer's own user, so menu/out/ isn't left owned by root; $1: the folder, menu or standin)
run() {
    dir="$1"
    shift
    docker run --rm --platform linux/amd64 -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$ROOT:/src" -w "/src/$dir" "$IMAGE" "$@"
}
if [ "$clean" = 1 ]; then
    run menu make clean
    run standin make clean
fi
# shellcheck disable=SC2086
run menu make -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)" $make_args
run standin make
ls -l "$ROOT/menu/out/nx2-flow.nro" "$ROOT/standin/build/subsdk"

if [ "$send" = 1 ]; then
    if [ -z "${NX_FTP:-}" ]; then
        echo "docker-build: set NX_FTP to the FTP address of the console, e.g. NX_FTP=192.168.1.136:1337" >&2
        exit 1
    fi
    curl -sS -T "$ROOT/menu/out/nx2-flow.nro" "ftp://$NX_FTP/switch/nx2-flow/nx2-flow.nro"
    echo "docker-build: sent to ftp://$NX_FTP/switch/nx2-flow/nx2-flow.nro"
    # (the stand-in on the card kept once, the first time: a later send doesn't put a build of this one over the original)
    bak="$(mktemp)"
    if ! curl -sSf -o /dev/null "ftp://$NX_FTP/nx2-flow/standin.nso.bak" 2>/dev/null &&
        curl -sSf -o "$bak" "ftp://$NX_FTP/nx2-flow/standin.nso" 2>/dev/null; then
        curl -sS -T "$bak" "ftp://$NX_FTP/nx2-flow/standin.nso.bak"
        echo "docker-build: the stand-in that was on the card kept as ftp://$NX_FTP/nx2-flow/standin.nso.bak"
    fi
    rm -f "$bak"
    curl -sS -T "$ROOT/standin/build/subsdk" "ftp://$NX_FTP/nx2-flow/standin.nso"
    echo "docker-build: sent to ftp://$NX_FTP/nx2-flow/standin.nso"
fi
