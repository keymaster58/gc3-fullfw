#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 keymaster (GC3-FullFW)
# The stock firmware runs this file at power-on when the SD card has a folder
# named "wifitest", and then does NOT start its cloud application (factory test
# hook). From here on we run from RAM with our own static BusyBox, so the
# install does not depend on any tool of the stock firmware.
S=$(dirname "$0")          # /mnt/wifitest
W=/tmp/akost

mkdir -p $W
mount -t tmpfs -o size=8m tmpfs $W
mkdir -p $W/bin
cp "$S/busybox"    $W/bin/busybox
cp "$S/install.sh" $W/install.sh
chmod 755 $W/bin/busybox
$W/bin/busybox --install -s $W/bin

cd / || exit 1
# shellcheck disable=SC2093  # exec is intentional; the lines below are the fallback if it fails
exec "$W/bin/busybox" sh "$W/install.sh" "$S"

# only reached if the static BusyBox could not start
echo "The GC3-FullFW installer could not start its tools on this camera. Nothing was changed." > /mnt/RESULT.txt
sync
