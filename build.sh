#!/bin/bash
# Builds build/PlantainAudio.driver (virtual devices) and build/Plantain.app (mixer).
set -euo pipefail
cd "$(dirname "$0")"
OUT=build
ARCH=$(uname -m)
mkdir -p "$OUT/obj"
# Compiler hardening: stack canaries and checked libc calls.
HARDEN="-fstack-protector-strong -D_FORTIFY_SOURCE=2"

echo "==> Driver"
DRV="$OUT/PlantainAudio.driver"
rm -rf "$DRV"
mkdir -p "$DRV/Contents/MacOS"
cp driver/Info.plist "$DRV/Contents/Info.plist"
clang -O2 -Wall $HARDEN -arch x86_64 -arch arm64 -mmacosx-version-min=11.0 -bundle \
  -framework CoreAudio -framework CoreFoundation \
  -o "$DRV/Contents/MacOS/PlantainAudio" driver/PlantainDriver.c
codesign --force --sign - "$DRV"

echo "==> App"
APP="$OUT/Plantain.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp app/Info.plist "$APP/Contents/Info.plist"
iconutil -c icns app/Plantain.iconset -o "$APP/Contents/Resources/Plantain.icns"
clang -O2 -Wall $HARDEN -arch "$ARCH" -mmacosx-version-min=13.0 -c app/Engine/PlantainEngine.c -o "$OUT/obj/PlantainEngine.o"
clang -O2 -Wall $HARDEN -arch "$ARCH" -mmacosx-version-min=13.0 -c app/Engine/PlantainVBAN.c -o "$OUT/obj/PlantainVBAN.o"
swiftc -O -target "$ARCH-apple-macosx13.0" -swift-version 5 \
  -import-objc-header app/Bridging.h -I app \
  app/Sources/*.swift "$OUT/obj/PlantainEngine.o" "$OUT/obj/PlantainVBAN.o" \
  -framework CoreAudio -framework AVFoundation -framework SwiftUI -framework AppKit \
  -o "$APP/Contents/MacOS/Plantain"
# Hardened runtime blocks code injection and unsigned libraries; audio input is the only exception.
codesign --force --options runtime --entitlements app/Plantain.entitlements --sign - "$APP"

echo "Built:"
echo "  $OUT/PlantainAudio.driver   (install with bash install-driver.sh)"
echo "  $OUT/Plantain.app"
