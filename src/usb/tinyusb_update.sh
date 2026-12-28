#!/usr/bin/env bash
# @file    tinyusb_update.sh
#
# @author  Daniel Zorychta
#
# @brief   Copy sources of TinyUSB used by dnx RTOS (USBD and USBH drivers) from the TinyUSB
#          repository to directory tinyusb. The same files as now are copied, then local changes are applied
#          (tinyusb_dnx.patch): remove these which are already in TinyUSB.
#
#          Usage: src/usb/tinyusb_update.sh <TinyUSB repository>
#
# @note    New OS abstraction functions (osal/osal.h) must be added to tusb_os.c, tests: simulator
#          tests "usbd" and "usbh" (workspace, tools/simtest.py) and kernel tools/tests.sh.

set -euo pipefail

if [ ! -f "${1:-}/src/tusb_option.h" ]; then
    echo "Usage: $(basename "$0") <TinyUSB repository>"
    exit 1
fi

REPO="$(cd "$1" && pwd)"
cd "$(dirname "$0")/tinyusb"

find . -type f ! -name 'LICENSE*' | while read -r file; do
    if [ -f "$REPO/src/$file" ]; then
        cp "$REPO/src/$file" "$file"
    else
        echo "File does not exist in the repository: $file"
    fi
done

cp "$REPO/LICENSE" LICENSE
patch -p1 < ../tinyusb_dnx.patch

ver() { sed -n "s/^#define TUSB_VERSION_$1 *//p" tusb_option.h; }
VERSION="$(ver MAJOR).$(ver MINOR).$(ver REVISION)+g$(git -C "$REPO" rev-parse --short=9 HEAD)"
sed -i "s/^PackageVersion: .*/PackageVersion: $VERSION/" LICENSE.spdx
echo "TinyUSB $VERSION"
