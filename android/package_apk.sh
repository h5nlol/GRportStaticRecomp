#!/bin/bash
# Stage the optimised arm64 libs and build the tester APK (release variant, debug-signed) -> friend_package/app-debug-arm64.apk
#   nativebuild/arm64-rel   (gen   , 30 fps)  -> libgravityport.so
#   nativebuild/arm64-rel60 (gen60s2, 60 fps) -> libgravityport60.so   (optional: skipped if missing)
#   nativebuild/arm64-rel120 (gen120, 120 fps experimental) -> libgravityport120.so (optional: falls back to the 60 fps lib)
set -e
cd "$(dirname "$0")"
SDK="${ANDROID_HOME:-$HOME/AppData/Local/Android/Sdk}"
export ANDROID_HOME=$SDK MSYS_NO_PATHCONV=1
(cd nativebuild/arm64-rel && PATH=$SDK/cmake/3.31.6/bin:$PATH ninja gravityport)
[ -d nativebuild/arm64-rel60 ] && (cd nativebuild/arm64-rel60 && PATH=$SDK/cmake/3.31.6/bin:$PATH ninja gravityport)
[ -d nativebuild/arm64-rel120 ] && (cd nativebuild/arm64-rel120 && PATH=$SDK/cmake/3.31.6/bin:$PATH ninja gravityport)
mkdir -p jnilibs-rel/arm64-v8a
cp nativebuild/arm64-rel/libgravityport.so jnilibs-rel/arm64-v8a/libgravityport.so
if [ -f nativebuild/arm64-rel60/libgravityport.so ]; then cp nativebuild/arm64-rel60/libgravityport.so jnilibs-rel/arm64-v8a/libgravityport60.so
else cp nativebuild/arm64-rel/libgravityport.so jnilibs-rel/arm64-v8a/libgravityport60.so; echo "WARNING: no 60 fps build, 60 fps option runs the 30 fps code"; fi
if [ -f nativebuild/arm64-rel120/libgravityport.so ]; then cp nativebuild/arm64-rel120/libgravityport.so jnilibs-rel/arm64-v8a/libgravityport120.so
else cp jnilibs-rel/arm64-v8a/libgravityport60.so jnilibs-rel/arm64-v8a/libgravityport120.so; echo "WARNING: no 120 fps build, 120 fps option runs the 60 fps code"; fi
# importer lib (own small lib, loaded by the launcher process)
(cd nativebuild/import-arm64-v8a && PATH=$SDK/cmake/3.31.6/bin:$PATH ninja)
cp nativebuild/import-arm64-v8a/libgrimport.so jnilibs-rel/arm64-v8a/libgrimport.so
# symbol names for crash reports (derived from the eboot, same as the gen code): bundled like the shaders
rm -rf app/src/main/assets/meta; mkdir -p app/src/main/assets/meta; cp ../meta/functions.json app/src/main/assets/meta/functions.json
rm -rf app/src/main/assets/shaders; mkdir -p app/src/main/assets/shaders
cp ../shadertool/out/*.spv ../shadertool/out/*.json app/src/main/assets/shaders/   # extracted to <files>/shaders by MainActivity
./gradlew.bat assembleRelease -q -Pabis=arm64-v8a -Pprebuilt="$(cygpath -m "$(pwd)")/jnilibs-rel"
mkdir -p friend_package
cp app/build/outputs/apk/release/app-release.apk friend_package/app-debug-arm64.apk
ls -la friend_package/app-debug-arm64.apk
