#!/bin/bash
# Builds the firmware with flash encryption (sdkconfig.flashenc) in both modes of ESP-IDF, to see that the bootloader fits in front of the
# partition table and that the layout of the flash is that of the normal build. Usage (in the ESP-IDF environment): build_flash_encryption.sh OUTDIR
# The result is not for a device: see sdkconfig.flashenc. The normal build (build/, sdkconfig) must be there and is not changed.
set -euo pipefail
cd "$(dirname "$0")/.."
out=${1:?output folder}
if grep -Eq '^CONFIG_(SECURE_FLASH_ENC_ENABLED|SECURE_BOOT|NVS_ENCRYPTION)=y' sdkconfig sdkconfig.defaults; then
    echo "::error::the normal build has a security feature that changes the chip for good"
    exit 1
fi
rows() { sed -e 's/#.*//' -e 's/[[:space:]]//g' -e '/^$/d' "$1"; }
if ! diff <(rows partitions.csv) <(rows partitions_flashenc.csv | grep -v '^nvs_keys,'); then
    echo "::error::partitions_flashenc.csv is not partitions.csv plus nvs_keys"
    exit 1
fi
for mode in DEVELOPMENT RELEASE; do
    b=$out/$mode
    mkdir -p "$b"
    echo "CONFIG_SECURE_FLASH_ENCRYPTION_MODE_$mode=y" > "$b/mode.defaults"
    what=build
    [ "$mode" = DEVELOPMENT ] && what="bootloader partition-table"     # the application is the same
    # shellcheck disable=SC2086
    idf.py -B "$b" -DIDF_TARGET=esp32p4 -DSDKCONFIG="$b/sdkconfig" -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.flashenc;$b/mode.defaults" \
        $what > "$b/build.log" 2>&1 || { tail -n 60 "$b/build.log"; echo "::error::the build with flash encryption ($mode) failed"; exit 1; }
    for l in CONFIG_SECURE_FLASH_ENC_ENABLED=y "CONFIG_SECURE_FLASH_ENCRYPTION_MODE_$mode=y" CONFIG_NVS_ENCRYPTION=y; do
        grep -qx "$l" "$b/sdkconfig" || { echo "::error::$l is missing ($mode)"; exit 1; }
    done
    echo "$mode:"
    grep -E 'binary size' "$b/build.log"
done
