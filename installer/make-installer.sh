#!/bin/bash
# Makes SameRoom-mac.pkg, which installs the plugin for the current user. No admin password needed.
# Usage: installer/make-installer.sh path/to/SameRoom.component output.pkg
set -euo pipefail
plugin=$1; out=$2; here=$(cd "$(dirname "$0")" && pwd)
version=$(plutil -extract CFBundleShortVersionString raw "$plugin/Contents/Info.plist")
work=$(mktemp -d); trap 'rm -r "$work"' EXIT
mkdir "$work/root"
ditto --norsrc --noextattr "$plugin" "$work/root/SameRoom.component"
codesign --verify --strict "$work/root/SameRoom.component"
pkgbuild --analyze --root "$work/root" "$work/parts.plist" >/dev/null
# Always install in the plugin folder, even if macOS knows of another copy, and allow going back a version.
plutil -replace 0.BundleIsRelocatable -bool NO "$work/parts.plist"
plutil -replace 0.BundleIsVersionChecked -bool NO "$work/parts.plist"
pkgbuild --root "$work/root" --component-plist "$work/parts.plist" --identifier com.sameroom.plugin.pkg \
    --version "$version" --install-location /Library/Audio/Plug-Ins/Components "$work/plugin.pkg" >/dev/null
sed "s/@VERSION@/$version/g" "$here/distribution.xml" > "$work/distribution.xml"
productbuild --distribution "$work/distribution.xml" --package-path "$work" --resources "$here/pages" "$out" >/dev/null
echo "made $out, version $version"
