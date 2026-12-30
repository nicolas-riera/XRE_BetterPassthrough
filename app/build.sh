#!/bin/sh
# Builds and signs the app with the SDK's tools alone. SDK=... and JDK=... override what is found here.
set -e
cd "$(dirname "$0")"
: "${SDK:=/c/Program Files/Unity/Hub/Editor/6000.0.67f1/Editor/Data/PlaybackEngines/AndroidPlayer/SDK}"
: "${JDK:=/c/Program Files/Unity/Hub/Editor/6000.0.67f1/Editor/Data/PlaybackEngines/AndroidPlayer/OpenJDK}"
BT=$(ls -d "$SDK"/build-tools/* | tail -1); JAR="$(ls -d "$SDK"/platforms/android-3* | head -1)/android.jar"
export JAVA_HOME="$JDK" PATH="$JDK/bin:$PATH"
rm -rf build; mkdir -p build/gen build/classes
"$BT/aapt2" compile --dir res -o build/res.zip
"$BT/aapt2" link -o build/base.apk -I "$JAR" --manifest AndroidManifest.xml --java build/gen build/res.zip
javac -nowarn --release 11 -classpath "$JAR" -d build/classes $(find src build/gen -name '*.java')
java -cp "$BT/lib/d8.jar" com.android.tools.r8.D8 --release --min-api 29 --lib "$JAR" --output build $(find build/classes -name '*.class')
(cd build && jar uf base.apk classes.dex)
"$BT/zipalign" -f 4 build/base.apk build/aligned.apk
KS=../out/dev.keystore; mkdir -p ../out
[ -f $KS ] || keytool -genkeypair -keystore $KS -storepass android -keypass android -alias dev -keyalg RSA -keysize 2048 -validity 10000 -dname CN=XRE >/dev/null 2>&1
java -jar "$BT/lib/apksigner.jar" sign --ks $KS --ks-pass pass:android --out ../out/BetterPassthrough.apk build/aligned.apk
echo out/BetterPassthrough.apk
