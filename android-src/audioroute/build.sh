#!/bin/sh
# Build AudioRoute.apk (ICS API 14+) with SDK build-tools + JDK 8; debug-signed (v1 JAR signature for ICS).
set -e; cd "$(dirname "$0")"
BT=${BT:-$HOME/Android/Sdk/build-tools/37.0.0}; JAR=${JAR:-$HOME/Android/Sdk/platforms/android-36/android.jar}; JDK=${JDK:-/usr/lib/jvm/java-8-openjdk/bin}
rm -rf build && mkdir -p build/classes build/dex
$JDK/javac -source 8 -target 8 -bootclasspath $JAR -d build/classes src/com/t4/audioroute/*.java 2>&1 | grep -v "^warning\|bootstrap" || true
$BT/d8 --min-api 14 --lib $JAR --output build/dex $(find build/classes -name '*.class')
$BT/aapt package -f -M AndroidManifest.xml -I $JAR -F build/unsigned.apk
(cd build/dex && zip -q ../unsigned.apk classes.dex)
$BT/zipalign -f 4 build/unsigned.apk build/aligned.apk
[ -f debug.keystore ] || $JDK/keytool -genkeypair -keystore debug.keystore -storepass android -keypass android -alias t4 -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=t4" >/dev/null 2>&1
$BT/apksigner sign --ks debug.keystore --ks-pass pass:android --v1-signing-enabled true --v2-signing-enabled false --min-sdk-version 14 --out AudioRoute.apk build/aligned.apk
echo built: $(ls -la AudioRoute.apk)
