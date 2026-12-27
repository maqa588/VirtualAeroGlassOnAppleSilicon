#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/src"
for file in build.cmd status.cmd lab.c xpnpt.c xpnpt.inf xpnpt_ioctl.h xptri.c; do
    perl -pe 's/\r?\n/\r\n/' "$file" > "$work/src/$file"
done
out=$(mktemp -d)/xpnpt.iso
hdiutil makehybrid -iso -joliet -default-volume-name XPNPT -o "$out" "$work/src"
echo "$out"
