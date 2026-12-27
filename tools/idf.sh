#!/usr/bin/env bash
# Runs idf.py on the firmware for one target, with ESP-IDF found on this machine (Linux and macOS; idf.ps1 on Windows).
#   tools/idf.sh [-t esp32s3|esp32] [-q] [-w <components>] [-p /dev/ttyUSB0|auto] [idf.py actions...]   default: esp32s3, auto, build
#   tools/idf.sh -t esp32 build flash monitor
# ESP-IDF v6.1, found in this order: a shell where it is active already; an install by the Espressif Installation
# Manager (its activation script in IDF_TOOLS_PATH or ~/.espressif/tools); IDF_PATH's export.sh, or ~/esp/esp-idf's (the
# classic installer). Each target has its build folder and its sdkconfig, in git: esp32s3 build/ and
# config/sdkconfig.esp32s3, esp32 build_esp32/ and config/sdkconfig.esp32. -q is the firmware for QEMU
# (tests/qemu/README.md), in build_qemu_<target>/. -w leaves components out ("device_ina3221 device_ads7128"), a driver
# that comes in a package: in a folder of its own, build_without_ina3221_ads7128/.
set -eo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"  # runit-esp

target=esp32s3
port=auto
qemu=
without=
while [ $# -gt 0 ]; do
    case "$1" in
        -t|--target) target="$2"; shift 2 ;;
        -p|--port)   port="$2"; shift 2 ;;
        -q|--qemu)   qemu=1; shift ;;
        -w|--without) without="$2"; shift 2 ;;
        *) break ;;
    esac
done
case "$target" in
    esp32s3) build="$here/build" ;;
    esp32)   build="$here/build_esp32" ;;
    *) echo "idf.sh: target esp32s3 or esp32, not $target" >&2; exit 2 ;;
esac
project=(-C "$here" -B "$build" "-DSDKCONFIG=$here/config/sdkconfig.$target")
[ -n "$qemu" ] && project=(-C "$here/tests/qemu" -B "$here/build_qemu_$target")
if [ -n "$without" ]; then
    names="${without//device_/}"
    project[3]="${project[3]}_without_${names// /_}"
    project+=("-DEXCLUDE_COMPONENTS=$without")
fi
actions=("$@")
[ ${#actions[@]} -eq 0 ] && actions=(build)

# Active: IDF_PATH, and the toolchain on PATH.
idf_active() {
    [ -n "$IDF_PATH" ] && [ -f "$IDF_PATH/tools/idf.py" ] && command -v xtensa-esp-elf-gcc >/dev/null 2>&1
}

if ! idf_active; then
    script=""
    for f in "${IDF_TOOLS_PATH:-$HOME/.espressif/tools}"/activate_idf_v6.1*.sh "$HOME"/.espressif/tools/activate_idf_v6.1*.sh; do
        [ -f "$f" ] && { script="$f"; break; }
    done
    if [ -z "$script" ]; then
        for d in "$IDF_PATH" "$HOME/esp/esp-idf" "$HOME/esp/v6.1/esp-idf"; do
            [ -n "$d" ] && [ -f "$d/export.sh" ] && { script="$d/export.sh"; break; }
        done
    fi
    if [ -n "$script" ]; then
        echo "ESP-IDF: $script"
        # shellcheck disable=SC1090
        . "$script" >/dev/null
    fi
fi
if ! idf_active; then
    echo "idf.sh: ESP-IDF v6.1 not found: install it with the Espressif Installation Manager (EIM), or set IDF_PATH to its folder." >&2
    exit 1
fi

port_args=()
[ -n "$port" ] && [ "$port" != auto ] && port_args=(-p "$port")
python="${IDF_PYTHON_ENV_PATH:+$IDF_PYTHON_ENV_PATH/bin/}python"
exec "$python" "$IDF_PATH/tools/idf.py" "${project[@]}" \
    "-DIDF_TARGET=$target" "${port_args[@]}" "${actions[@]}"
