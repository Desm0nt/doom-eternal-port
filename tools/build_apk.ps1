# DOOM Eternal Mobile: build libdm.so (DM_GAME=eternal, Release -O2) and the adrenotools hook libraries, package the Android app around
# them (Gradle assembleRelease, app id org.doometernal.port) and sign it.
# Usage (from anywhere): powershell -File tools/build_apk.ps1 [-Install <adb serial>] [-DriverApk <release apk>] [-Validation]
#
# Needs the git submodule (git submodule update --init --recursive) and:
#   ANDROID_HOME     Android SDK with NDK 29.0.14206865 (or ANDROID_NDK_HOME), build-tools (apksigner), platform-tools (adb), CMake + Ninja
#   JAVA_HOME        JDK 17+ (Gradle's Android plugin)
#   GRADLE           Gradle launcher (default: gradle on PATH)
#   PYTHON           Python 3 used by the Gradle string generator (default: python on PATH)
#   DM_KEYSTORE      signing keystore (default: the Android debug keystore, ~/.android/debug.keystore)
#   DM_KEYSTORE_PASS keystore and key password (default: android); DM_KEY_ALIAS (default: androiddebugkey)
#   DM_BUILD_TOOLS   build-tools version to sign with (default: the newest installed)
# Keystores never go into this repository (.gitignore excludes *.keystore / *.jks).
#
# The native tree work/build-android is configured on the first run (Ninja, NDK toolchain, android-31, Release, DM_GAME=eternal, -O2,
# no translator and no old HLE NVN: route B). The bundled Vulkan driver (Mesa Turnip with the port's patch, drivers/README.md) is taken
# from work/driver-assets/drivers/; -DriverApk <a released DOOM-Eternal-Mobile-*.apk> copies it out of that APK first. Without it the
# APK is built anyway and Adreno phones use the system driver.
# Output: dist/DOOM-Eternal-Mobile-v<version>-arm64.apk (+ SHA256SUMS.txt); the version comes from dm/android/eternal/VERSION.
param([string]$Install = '', [string]$DriverApk = '', [switch]$Validation)
# Continue: Windows PowerShell turns any stderr line of a native tool into a stop; every step checks $LASTEXITCODE instead
$ErrorActionPreference = 'Continue'
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root
function Env-Or([string]$name, [string]$default) { $v = [Environment]::GetEnvironmentVariable($name); if ($v) { $v } else { $default } }
$win = ($IsWindows -or $env:OS -eq 'Windows_NT')
if (-not $env:ANDROID_HOME) { throw 'Set ANDROID_HOME to the Android SDK' }
$env:ANDROID_SDK_ROOT = $env:ANDROID_HOME
$env:PYTHONUTF8 = '1'
$gradle = Env-Or 'GRADLE' 'gradle'
$python = Env-Or 'PYTHON' 'python'
$ndk = Env-Or 'ANDROID_NDK_HOME' (Join-Path $env:ANDROID_HOME 'ndk/29.0.14206865')
if (-not (Test-Path "$ndk/build/cmake/android.toolchain.cmake")) { throw "Android NDK r29 not found at $ndk (install NDK 29.0.14206865 or set ANDROID_NDK_HOME)" }
$keystore = Env-Or 'DM_KEYSTORE' (Join-Path $HOME '.android/debug.keystore')
$kspass = Env-Or 'DM_KEYSTORE_PASS' 'android'
$alias = Env-Or 'DM_KEY_ALIAS' 'androiddebugkey'
$bt = Env-Or 'DM_BUILD_TOOLS' ((Get-ChildItem "$env:ANDROID_HOME/build-tools" -Directory | Sort-Object { [version]($_.Name -replace '[^0-9.].*$', '') } | Select-Object -Last 1).Name)
$apksigner = Join-Path $env:ANDROID_HOME "build-tools/$bt/apksigner$(if ($win) { '.bat' })"
$adb = Join-Path $env:ANDROID_HOME 'platform-tools/adb'
$hostTag = if ($win) { 'windows-x86_64' } elseif ($IsMacOS) { 'darwin-x86_64' } else { 'linux-x86_64' }
$strip = Join-Path $ndk "toolchains/llvm/prebuilt/$hostTag/bin/llvm-strip$(if ($win) { '.exe' })"
$ver = (Get-Content dm/android/eternal/VERSION -Raw).Trim()
$bdir = 'work/build-android'
$jdir = 'work/jni'
if (-not (Test-Path third_party/libadrenotools/CMakeLists.txt)) { throw 'third_party/libadrenotools is empty: git submodule update --init --recursive' }
New-Item -ItemType Directory -Force work/logs, $jdir/arm64-v8a, dist | Out-Null

if (-not (Test-Path $bdir/CMakeCache.txt)) {
    $tc = ((Resolve-Path "$ndk/build/cmake/android.toolchain.cmake").Path -replace '\\', '/')
    & cmake -S dm/android -B $bdir -G Ninja "-DCMAKE_TOOLCHAIN_FILE=$tc" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-31 `
        -DCMAKE_BUILD_TYPE=Release -DDM_GAME=eternal -DDM_OPT=-O2 -DDM_WITH_TRANSLATOR=OFF -DDM_WITH_HLE_NVN=OFF *> work/logs/native-configure.log
    if ($LASTEXITCODE) { throw 'Native configure failed (work/logs/native-configure.log)' }
}
& cmake --build $bdir --target dm *> work/logs/native-dm.log
if ($LASTEXITCODE) { throw 'Native build failed (work/logs/native-dm.log)' }
# adrenotools hook libraries (loaded from nativeLibraryDir when a custom Vulkan driver such as Turnip is chosen)
& cmake --build $bdir --target main_hook file_redirect_hook gsl_alloc_hook hook_impl *> work/logs/native-hooks.log
if ($LASTEXITCODE) { throw 'Hook build failed (work/logs/native-hooks.log)' }
# debug sections dropped, the symbol table kept (crash reports name functions)
Remove-Item -Force $jdir/arm64-v8a/*.so -ErrorAction SilentlyContinue
& $strip --strip-debug -o $jdir/arm64-v8a/libdm.so $bdir/libdm.so
if ($LASTEXITCODE) { throw 'llvm-strip failed' }
foreach ($f in (Get-ChildItem $bdir/adrenotools -Recurse -Filter '*.so')) {
    & $strip --strip-debug -o (Join-Path $jdir/arm64-v8a $f.Name) $f.FullName
    if ($LASTEXITCODE) { throw "llvm-strip failed: $($f.Name)" }
}
# -Validation: package the Khronos validation layer for DM_VK_VALIDATION=1 runs. Download the Android release of
# Vulkan-ValidationLayers yourself and put arm64-v8a/libVkLayer_khronos_validation.so under work/vvl (not redistributed here).
if ($Validation) {
    $layer = Get-ChildItem work/vvl -Recurse -Filter libVkLayer_khronos_validation.so | Where-Object { $_.FullName -match 'arm64-v8a' } | Select-Object -First 1
    if (-not $layer) { throw 'No arm64-v8a libVkLayer_khronos_validation.so under work/vvl' }
    Copy-Item $layer.FullName $jdir/arm64-v8a/
}

# Bundled Vulkan driver: -DriverApk copies assets/drivers/* out of a released APK into work/driver-assets/drivers
if ($DriverApk) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead((Resolve-Path $DriverApk).Path)
    try {
        $n = 0
        foreach ($e in $zip.Entries) {
            if ($e.FullName -notlike 'assets/drivers/*' -or -not $e.Name) { continue }
            $dst = Join-Path 'work/driver-assets' ($e.FullName.Substring('assets/'.Length))
            New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($e, $dst, $true); $n++
        }
        if (-not $n) { throw "$DriverApk has no assets/drivers/" }
        Write-Host "driver packages copied from $DriverApk ($n files) into work/driver-assets/drivers"
    } finally { $zip.Dispose() }
}
$fa = 'work/front-assets'
if (Test-Path $fa) { Remove-Item -Recurse -Force $fa }
New-Item -ItemType Directory -Force $fa | Out-Null
if (Test-Path work/driver-assets/drivers) { Copy-Item -Recurse work/driver-assets/drivers $fa }
else { Write-Warning 'No driver package in work/driver-assets/drivers (see drivers/README.md): the APK is built without the bundled Turnip, Adreno phones will use the system driver' }
# gamepad themes and the default on-screen layout of the front end (nx2android themes, MIT)
Copy-Item -Recurse dm/android/front-assets/* $fa
$drv = '-PdmDriverAssets=' + ((Resolve-Path $fa).Path -replace '\\', '/')
$jni = (Resolve-Path $jdir).Path -replace '\\', '/'

Remove-Item -Recurse -Force dm/android/app/build/outputs/apk/release -ErrorAction SilentlyContinue
& $gradle -p dm/android :app:assembleRelease '-PdmGame=eternal' '-PdmAppId=org.doometernal.port' "-PdmPython=$python" "-PdmPrebuiltJni=$jni" $drv --console plain *> work/logs/gradle-apk.log
if ($LASTEXITCODE) { throw 'APK build failed (work/logs/gradle-apk.log)' }
$in = Get-ChildItem dm/android/app/build/outputs/apk/release -Filter '*.apk' | Select-Object -First 1
if (-not $in) { throw 'Gradle made no release APK (work/logs/gradle-apk.log)' }
if (-not (Test-Path $keystore)) { throw "Keystore not found: $keystore (set DM_KEYSTORE)" }
$apk = "dist/DOOM-Eternal-Mobile-v$ver-arm64.apk"
& $apksigner sign --ks $keystore --ks-pass "pass:$kspass" --key-pass "pass:$kspass" --ks-key-alias $alias --out $apk $in.FullName
if ($LASTEXITCODE) { throw 'APK signing failed' }
Remove-Item -Force "$apk.idsig" -ErrorAction SilentlyContinue
$sha = (Get-FileHash -Algorithm SHA256 $apk).Hash.ToLower()
"$sha *$(Split-Path -Leaf $apk)" | Set-Content -Encoding ascii dist/SHA256SUMS.txt
Get-Item $apk | Select-Object FullName, Length
Write-Host "SHA-256 $sha"
if ($Install) {
    & $adb -s $Install install -r $apk
    if ($LASTEXITCODE) { throw 'APK installation failed' }
}
