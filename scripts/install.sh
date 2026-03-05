#!/bin/bash
set -e

DRIVER_NAME="Vudio"
DRIVER_BUNDLE="${DRIVER_NAME}.driver"
INSTALL_DIR="/Library/Audio/Plug-Ins/HAL"
BUILD_DIR="$(cd "$(dirname "$0")/.." && pwd)/build"

if [ ! -d "${BUILD_DIR}/${DRIVER_BUNDLE}" ]; then
    echo "Error: ${DRIVER_BUNDLE} not found in ${BUILD_DIR}. Run 'make' first."
    exit 1
fi

echo "Installing ${DRIVER_BUNDLE}..."
sudo cp -R "${BUILD_DIR}/${DRIVER_BUNDLE}" "${INSTALL_DIR}/"
sudo chown -R root:wheel "${INSTALL_DIR}/${DRIVER_BUNDLE}"

echo "Restarting coreaudiod..."
sudo launchctl stop com.apple.audio.coreaudiod
sudo launchctl start com.apple.audio.coreaudiod

echo "Done. Vudio should now appear in Sound settings."
