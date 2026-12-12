#!/bin/sh
# Build a small, ordinary UIKit test app for the iDroid IPA install path.
set -eu
cd "$(dirname "$0")/.."
outdir=${1:-build/guest-apps}
src=tests/guest-apps/WebSmoke
staging=build/guest-apps/WebSmoke-stage
app=$staging/Payload/WebSmoke.app
mkdir -p "$app" "$outdir"
cp "$src/Info.plist" "$app/Info.plist"
sdk=$(xcrun --sdk iphoneos --show-sdk-path)
xcrun --sdk iphoneos clang -arch arm64e -isysroot "$sdk" -miphoneos-version-min=27.0 \
  -O1 -fobjc-arc -framework UIKit "$src/main.m" -o "$app/WebSmoke"
xcrun codesign --force --sign - --timestamp=none "$app"
(cd "$staging"; COPYFILE_DISABLE=1 zip -qr - Payload) > "$outdir/iDroid-WebSmoke.ipa"
(cd "$outdir"; shasum -a 256 iDroid-WebSmoke.ipa > iDroid-WebSmoke.ipa.sha256)
