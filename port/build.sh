#!/bin/bash
# Build the ported APK from the original iNavi 3DA 5.1 APK.
#
# usage: build.sh <original.apk> <keystore> <output.apk>
#
# Needs apktool, baksmali, zipalign, apksigner, javac and python3, plus
#   ANDROID_JAR  platform android.jar, API 23 or later
#   D8           the d8 script of the Android build tools
#   KS_PASS      keystore password (default: android)
set -euo pipefail

original=$(realpath "$1"); keystore=$(realpath "$2"); output=$(realpath -m "$3")
here=$(cd "$(dirname "$0")" && pwd)
: "${ANDROID_JAR:?}" "${D8:?}"
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
tree=$work/tree

apktool -q d -f -o "$tree" "$original"

# Native libraries: remove the text relocations that made Android refuse to load them.
mv "$tree/lib/armeabi" "$tree/lib/armeabi-v7a"
python3 -I "$here/fix_textrel.py" "$tree"/lib/armeabi-v7a/*.so

# PVRTC software decoder for non-PowerVR GPUs.
cp "$here"/lib/armeabi-v7a/*.so "$tree/lib/armeabi-v7a/"

# App code and manifest.
python3 -I "$here/patch_app.py" "$tree"

# Classes added by the port.
mkdir -p "$work/classes" "$work/dex"
javac -nowarn -Xlint:-options -source 8 -target 8 -encoding UTF-8 \
    -bootclasspath "$ANDROID_JAR" -d "$work/classes" $(find "$here/src" -name '*.java')
"$D8" --min-api 8 --lib "$ANDROID_JAR" --output "$work/dex" $(find "$work/classes" -name '*.class')
baksmali d -o "$tree/smali" "$work/dex/classes.dex"

apktool -q b -o "$work/unsigned.apk" "$tree"
zipalign -f -p 4 "$work/unsigned.apk" "$work/aligned.apk"
apksigner sign --ks "$keystore" --ks-pass "pass:${KS_PASS:-android}" --out "$output" "$work/aligned.apk"
rm -f "$output.idsig"
echo "built $output"
