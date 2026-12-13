#!/bin/bash
# Installs the Plantain virtual audio driver and restarts Core Audio (asks for your password).
set -euo pipefail
cd "$(dirname "$0")"
[ -d build/PlantainAudio.driver ] || bash build.sh
sudo rm -rf /Library/Audio/Plug-Ins/HAL/PlantainAudio.driver
sudo cp -R build/PlantainAudio.driver /Library/Audio/Plug-Ins/HAL/
sudo chown -R root:wheel /Library/Audio/Plug-Ins/HAL/PlantainAudio.driver
sudo killall -9 coreaudiod || true
echo "Installed. Plantain devices should appear in Sound settings within a few seconds."
