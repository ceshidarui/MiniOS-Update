#!/bin/bash
# Build a single self-contained debug-signed APK for the MiniOS Chat Android client.
#
# NOTE: d8 (build-tools 33, R8 3.3) aborts with an internal NPE on class files
# produced by JDK 25, so this script pins the compile step to JDK 17.
set -e
cd "$(dirname "$0")"

SDK=/home/user/Doubao/chats/38459134247169026/android-sdk
BT=$SDK/android-13
JAR=$SDK/android-33-ext5/android.jar
JAVAC=${JAVAC:-/home/user/Doubao/chats/38459134247169026/tools/jdk-17.0.21.1+2/bin/javac}

rm -rf classes dex build
mkdir -p classes dex build

echo "[1/6] aapt2 link (manifest -> base.apk)"
$BT/aapt2 link -o build/base.apk -I "$JAR" --manifest AndroidManifest.xml

echo "[2/6] javac (JDK 17, java 8 bytecode)"
$JAVAC -source 8 -target 8 -nowarn -cp "$JAR" -d classes \
    src/com/minios/chat/ChatCore.java src/com/minios/chat/MainActivity.java

echo "[3/6] d8 -> classes.dex"
$BT/d8 --lib "$JAR" --min-api 21 --output dex $(find classes -name '*.class')

echo "[4/6] add classes.dex into apk"
cp build/base.apk build/unsigned.apk
( cd dex && zip -q -j ../build/unsigned.apk classes.dex )

echo "[5/6] zipalign"
$BT/zipalign -f 4 build/unsigned.apk build/aligned.apk

echo "[6/6] sign"
if [ ! -f debug.keystore ]; then
  keytool -genkeypair -v -keystore debug.keystore -alias androiddebugkey \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -storepass android -keypass android -dname "CN=debug, O=miniOS, C=CN"
fi
$BT/apksigner sign --ks debug.keystore --ks-pass pass:android \
  --key-pass pass:android --out build/MiniOSChat.apk build/aligned.apk 2>/dev/null

echo "DONE: build/MiniOSChat.apk"
ls -l build/MiniOSChat.apk