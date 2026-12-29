#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# Preview-only adaptation of Prism's Linux packaging. No release/update feed or signing credentials.
set -euo pipefail
case "${APPIMAGE_ARCH:?}" in
  x86_64|aarch64) ;;
  *) echo "Unsupported AppImage architecture" >&2; exit 1 ;;
esac
test "$(uname -m)" = "$APPIMAGE_ARCH"
appdir=install-appdir
app_id=dev.packloom.Launcher
cmake --install build --config Release --prefix "$appdir"
test -x "$appdir/bin/packloomlauncher"
test -f "$appdir/share/applications/$app_id.desktop"
test -f "$appdir/share/icons/hicolor/256x256/apps/$app_id.png"
# Match Prism's AppImage bundling, with our own app identity and no updater.
# Exclude the unrelated Qt plugins that upstream strips, without changing the Qt installation.
test -d "${QT_PLUGIN_PATH:?}"
shopt -s nullglob
plugins=()
for plugin in "$QT_PLUGIN_PATH"/*/*.so; do
  case "$plugin" in
    */printsupport/*|*/sqldrivers/*|*/help/*|*/designer/*|*/qmltooling/*|*/qmlls/*|*/qmllint/*|*/platformthemes/libqgtk3.so) continue ;;
  esac
  plugins+=("$plugin")
done
(("${#plugins[@]}" > 0))
sharun lib4bin --hard-links --with-hooks --dst-dir "$appdir" \
  "$appdir"/bin/* "${plugins[@]}" \
  "/usr/lib/$(dpkg-architecture -qDEB_HOST_MULTIARCH)/libssl.so.3"
find "$appdir" \( -type f -o -type l \) -name '*gamemode*' -exec rm -f -- {} +
printf '%s\n' 'PACKLOOMLAUNCHER_DISABLE_GLVULKAN=1' 'QT_QPA_PLATFORMTHEME=xdgdesktopportal' >> "$appdir/.env"
ln -s "$app_id.metainfo.xml" "$appdir/share/metainfo/$app_id.appdata.xml"
ln -s "share/applications/$app_id.desktop" "$appdir/$app_id.desktop"
ln -s "share/icons/hicolor/256x256/apps/$app_id.png" "$appdir/$app_id.png"
mv "$appdir/sharun" "$appdir/AppRun"
test -x "$appdir/AppRun"
destination="PackLoom-Linux-$APPIMAGE_ARCH.AppImage"
APPIMAGE_EXTRACT_AND_RUN=1 mkappimage "$appdir" "$destination"
test -s "$destination"
file "$destination"
# Exercise the packaged launcher without opening a game, account, or user data.
QT_QPA_PLATFORM=offscreen APPIMAGE_EXTRACT_AND_RUN=1 timeout 60s "./$destination" --version
