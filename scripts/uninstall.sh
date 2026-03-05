#!/bin/bash
set -e

DRIVER_NAME="Vudio"
DRIVER_BUNDLE="${DRIVER_NAME}.driver"
INSTALL_DIR="/Library/Audio/Plug-Ins/HAL"

if [ ! -d "${INSTALL_DIR}/${DRIVER_BUNDLE}" ]; then
    echo "${DRIVER_BUNDLE} is not installed."
    exit 0
fi

echo "Removing ${DRIVER_BUNDLE}..."
sudo rm -rf "${INSTALL_DIR}/${DRIVER_BUNDLE}"

echo "Restarting coreaudiod..."
sudo launchctl stop com.apple.audio.coreaudiod
sudo launchctl start com.apple.audio.coreaudiod

echo "Done. Vudio has been uninstalled."
