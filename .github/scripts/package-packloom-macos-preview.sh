#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Native preview bundle only: ad-hoc signature, no notarization or distribution certificate.
set -euo pipefail
cmake --install build --config Release --prefix install-macos
app=install-macos/packloomlauncher.app
test -d "$app"
test -x "$app/Contents/MacOS/packloomlauncher"
test -f "$app/Contents/Resources/PackLoomLauncher.icns"
test "$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$app/Contents/Info.plist")" = dev.packloom.Launcher
test "$(/usr/libexec/PlistBuddy -c 'Print CFBundleExecutable' "$app/Contents/Info.plist")" = packloomlauncher
lipo -verify_arch x86_64 arm64 "$app/Contents/MacOS/packloomlauncher"
mv "$app" "install-macos/PackLoom Launcher.app"
app="install-macos/PackLoom Launcher.app"
codesign --force --deep --sign - --entitlements program_info/AdhocSignedApp.entitlements --options runtime "$app"
codesign --verify --deep --strict --verbose=2 "$app"
# Verify the native Apple Silicon slice loads its bundled Qt libraries.
QT_QPA_PLATFORM=offscreen "$app/Contents/MacOS/packloomlauncher" --version
ditto -c -k --sequesterRsrc --keepParent "$app" PackLoom-macOS-universal.zip
test -s PackLoom-macOS-universal.zip
