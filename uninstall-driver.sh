#!/bin/bash
set -euo pipefail
sudo rm -rf /Library/Audio/Plug-Ins/HAL/PlantainAudio.driver
sudo killall -9 coreaudiod || true
echo "Plantain driver removed."
