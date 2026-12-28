#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/src/triton9/compat"
for file in build.cmd status.cmd lab.c xpnpt.c xpnpt.inf xpnpt_ioctl.h xptri.c \
    xpnpt_d3d11.h xpnpt_d3d11.c xpd3d9.cpp xpd3d9.def d3d9test.cpp \
    xpd3d8.cpp xpd3d8.def d3d8_min.h d3d8test.cpp xpddraw.cpp xpddraw.def \
    ddraw7_min.h ddrawtest.cpp xpopengl32.cpp xpopengl32.def xpicd.def xpgl_icd_table.h gltest.cpp wglgears.cpp; do
    perl -pe 's/\r?\n/\r\n/' "$file" > "$work/src/$file"
done
for file in vagvbe.c videoprt_min.h vagdisp.c vagdd.c vagnptring.h vagnptring.c vagshaders.h build-display.cmd vagcursor.h vagcursor-miniport.c vagkernelnpt.h vagkernelnpt-miniport.c; do
    perl -pe 's/\r?\n/\r\n/' "../../drivers/xp-vbe/$file" > "$work/src/$file"
done
for file in tritonDDI9.h tritonDDI9_ff.c tritonDDI9_shader.c tritonDDI9_sm4.h tritonDxbc.c tritonDxbc.h; do
    perl -pe 's/\r?\n/\r\n/' "triton9/$file" > "$work/src/triton9/$file"
done
for file in stdint.h triton_log.h npt_workaround.h; do
    perl -pe 's/\r?\n/\r\n/' "triton9/compat/$file" > "$work/src/triton9/compat/$file"
done
out=$(mktemp -d)/xpnpt.iso
hdiutil makehybrid -iso -joliet -default-volume-name XPNPT -o "$out" "$work/src"
echo "$out"
