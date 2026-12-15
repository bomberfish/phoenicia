#!/bin/bash
# Phoenicia deploy script: build on VM, fetch appx to Mac, optionally deploy
set -euo pipefail

VM_HOST="builder@192.168.87.33"
VM_SRC="C:\\phoenicia"
MSBUILD='"C:\Program Files (x86)\MSBuild\12.0\Bin\MSBuild.exe"'
APPDEPLOY='"C:\Program Files (x86)\Microsoft SDKs\Windows Phone\v8.1\Tools\AppDeploy\AppDeployCmd.exe"'
VCXPROJ="$VM_SRC\\WPDiscord.vcxproj"
# Each build gets a higher package version (1.0.N.0) so the phone can take
# it as an in-place /update, which keeps the app's data. N lives on the VM so
# that every checkout building for this phone shares it.
REV_FILE='C:\phoenicia_deploy_rev.txt'
LOCAL_OUT="$(dirname "$0")/../build"

SKIP_BUILD=0
SKIP_SYNC=0
DEPLOY=0
# Debug: no optimisation and the checked C++ runtime, for finding faults.
# Release is what the phone should run day to day: it is several times
# faster in the host's own code.
CONFIG=Debug

for arg in "$@"; do
    case "$arg" in
        --skip-build) SKIP_BUILD=1 ;;
        --skip-sync)  SKIP_SYNC=1 ;;
        --deploy)     DEPLOY=1 ;;
        --release)    CONFIG=Release ;;
        --debug)      CONFIG=Debug ;;
        --help|-h)
            echo "Usage: deploy.sh [--release] [--skip-build] [--skip-sync] [--deploy]"
            echo "  --release     Build (or pick up) the optimised Release package, not Debug"
            echo "  --skip-build  Skip MSBuild, use last build output"
            echo "  --skip-sync   Skip syncing source files to VM"
            echo "  --deploy      Deploy to USB-connected phone via AppDeployCmd"
            exit 0 ;;
    esac
done

mkdir -p "$LOCAL_OUT"

# Step 1: Sync source files to VM
if [ "$SKIP_SYNC" -eq 0 ] && [ "$SKIP_BUILD" -eq 0 ]; then
    echo "==> Syncing source to VM..."
    # Create staging dir
    ssh "$VM_HOST" 'mkdir C:\tmp\phoenicia_sync 2>NUL & echo OK'

    # Sync all source directories
    for dir in bridge host renderer platform borg setup test; do
        if [ -d "src/$dir" ]; then
            scp -r src/$dir/* "$VM_HOST:C:\\tmp\\phoenicia_sync\\" 2>/dev/null || true
        fi
    done

    # The app's own files at the top of the tree are built too, and are not
    # under src: they were never synced, so changes to them never shipped.
    # Copied only when changed (build/.synced keeps what was sent last):
    # touching them makes MSBuild recompile the XAML sources in its first
    # pass, before the second pass has written the .g.hpp they include, and
    # the link then fails.  So when one changes, those objects go too, and
    # are built from scratch in the right order.
    XAML_DIRTY=0
    mkdir -p "$LOCAL_OUT/.synced"
    for f in App.xaml App.xaml.cpp App.xaml.h pch.h pch.cpp; do
        [ -f "$f" ] || continue
        sum=$(md5 -q "$f" 2>/dev/null || md5sum "$f" | cut -d' ' -f1)
        if [ "$(cat "$LOCAL_OUT/.synced/$f" 2>/dev/null)" != "$sum" ]; then
            scp -q "$f" "$VM_HOST:C:/phoenicia/$f" && echo "$sum" > "$LOCAL_OUT/.synced/$f"
            echo "  synced: $f"
            XAML_DIRTY=1
        fi
    done
    # the project file: copied when it changes (it needs no XAML clean-up)
    for f in WPDiscord.vcxproj; do
        sum=$(md5 -q "$f" 2>/dev/null || md5sum "$f" | cut -d' ' -f1)
        if [ "$(cat "$LOCAL_OUT/.synced/$f" 2>/dev/null)" != "$sum" ]; then
            scp -q "$f" "$VM_HOST:C:/phoenicia/$f" && echo "$sum" > "$LOCAL_OUT/.synced/$f"
            echo "  synced: $f"
        fi
    done

    # third-party sources (libwebp): built in place, outside src (their
    # names, dec.c, utils.h, would meet the same-name copy below); the whole
    # tree is copied when anything in it changes
    if [ -d third_party ]; then
        sum=$(find third_party -type f | LC_ALL=C sort | xargs cat | (md5 -q 2>/dev/null || md5sum | cut -d' ' -f1))
        if [ "$(cat "$LOCAL_OUT/.synced/third_party" 2>/dev/null)" != "$sum" ]; then
            scp -q -r third_party "$VM_HOST:C:/phoenicia/" && echo "$sum" > "$LOCAL_OUT/.synced/third_party"
            echo "  synced: third_party"
        fi
    fi

    # Copy each file over the same-named one under C:\phoenicia\src. This
    # must stay on one line: cmd.exe (the VM's ssh shell) ends the command
    # at the first newline, which silently skipped the whole copy.
    ssh "$VM_HOST" "powershell -Command \"Get-ChildItem C:\\tmp\\phoenicia_sync -File | Where-Object { @('.c','.cpp','.h','.inc','.xaml') -contains \$_.Extension } | ForEach-Object { \$s=\$_; Get-ChildItem C:\\phoenicia\\src -Recurse -Filter \$s.Name -File | ForEach-Object { if ((Get-FileHash \$s.FullName).Hash -ne (Get-FileHash \$_.FullName).Hash) { Copy-Item \$s.FullName \$_.FullName -Force; Write-Host ('  synced: ' + \$_.FullName) } } }; echo 'Sync complete.'\"" | tr -d '\r' | tee "$LOCAL_OUT/.synced/last.txt"
    grep -q 'synced: .*\.xaml$' "$LOCAL_OUT/.synced/last.txt" && XAML_DIRTY=1
    if [ "$XAML_DIRTY" -eq 1 ]; then
        echo "  XAML sources changed: their objects are rebuilt"
        ssh "$VM_HOST" "cd /d C:\\phoenicia\\ARM\\$CONFIG 2>NUL && del /q App.xaml.obj MainPage.xaml.obj SetupPage.xaml.obj XamlTypeInfo.g.obj XamlTypeInfo.Impl.g.obj pch.obj WPDiscord.pch 2>NUL" >/dev/null || true
    fi
fi

# Step 2: Build
if [ "$SKIP_BUILD" -eq 0 ]; then
    REV=$(ssh "$VM_HOST" "type $REV_FILE 2>NUL" | tr -dc '0-9')
    REV=$(( ${REV:-1} + 1 ))
    ssh "$VM_HOST" "echo $REV >$REV_FILE" >/dev/null
    sed "s/\\(<Identity [^>]*Version=\"\\)[0-9.]*\"/\\11.0.$REV.0\"/" Package.appxmanifest > "$LOCAL_OUT/Package.appxmanifest"
    scp -q "$LOCAL_OUT/Package.appxmanifest" "$VM_HOST:C:/phoenicia/Package.appxmanifest"
    ssh "$VM_HOST" "rmdir /s /q $VM_SRC\\AppPackages 2>NUL" >/dev/null || true
    echo "==> Building on VM (version 1.0.$REV.0, $CONFIG)..."
    ssh "$VM_HOST" "$MSBUILD $VCXPROJ /p:Configuration=$CONFIG /p:Platform=ARM /v:minimal 2>&1" | tail -15
    echo "==> Build complete."
fi

# Step 3: Fetch appx to Mac
echo "==> Fetching appx..."
REV=$(ssh "$VM_HOST" "type $REV_FILE 2>NUL" | tr -dc '0-9')
# MSBuild names a Debug package ..._ARM_Debug and a Release one ..._ARM
SUFFIX=""
[ "$CONFIG" = Debug ] && SUFFIX="_Debug"
APPX_NAME="WPDiscord_1.0.$REV.0_ARM$SUFFIX.appx"
APPX_WIN="$VM_SRC\\AppPackages\\WPDiscord\\WPDiscord_1.0.$REV.0_ARM${SUFFIX}_Test\\$APPX_NAME"
REMOTE_APPX="C:/phoenicia/AppPackages/WPDiscord/WPDiscord_1.0.$REV.0_ARM${SUFFIX}_Test/$APPX_NAME"
scp "$VM_HOST:$REMOTE_APPX" "$LOCAL_OUT/$APPX_NAME"
echo "==> Saved to $LOCAL_OUT/$APPX_NAME"
ls -lh "$LOCAL_OUT/$APPX_NAME"

# Step 4: Deploy to phone (requires USB forwarded to VM)
#
# A deploy is an in-place /update, which keeps all app data (the login in
# LocalFolder and the Discord resources in LocalCacheFolder). /update only
# accepts a higher version than the installed one (else 0x81030137), hence
# the build counter. When it can't be used (app not installed, or a newer
# version is installed), the app is reinstalled, which wipes its data, so
# LocalFolder is snapshotted before and restored after; the resources are
# downloaded again by the setup page. The snapshot stays on the VM in
# $STATE_DIR; it holds the auth token, so it is never copied to the Mac.
# The IP-over-USB link drops often, so phone commands are retried. ISETool
# also fails on files the running app has open, so the app must not keep
# files open between writes.
ISETOOL='"C:\Program Files (x86)\Microsoft SDKs\Windows Phone\v8.1\Tools\IsolatedStorageExplorerTool\ISETool.exe"'
PRODUCT_ID="a1b2c3d4-e5f6-7890-abcd-ef1234567890"
STATE_DIR='C:\phoenicia_state'
STATE_TMP='C:\phoenicia_state_tmp'

phone() {
    local out i
    for i in 1 2 3 4 5 6 7 8; do
        out=$(ssh "$VM_HOST" "$1" 2>&1 | tr -d '\r')
        # ISETool can print Done after a file error (e.g. a file the running
        # app holds open), having skipped the rest of the copy.
        if echo "$out" | grep -q '^Done' && ! echo "$out" | grep -q 'Error:'; then return 0; fi
        echo "    (attempt $i: $(echo "$out" | grep -m1 Error))" >&2
        sleep 8
    done
    echo "$out" >&2
    return 1
}

# Like phone(), but gives up at once on errors other than the link dropping.
phone_once() {
    local out i
    for i in 1 2 3 4 5 6 7 8; do
        out=$(ssh "$VM_HOST" "$1" 2>&1 | tr -d '\r')
        if echo "$out" | grep -q '^Done' && ! echo "$out" | grep -q 'Error:'; then return 0; fi
        echo "$out" | grep -q 'gracefully closed\|Unspecified error' || break
        sleep 8
    done
    echo "    ($(echo "$out" | grep -m1 Error))" >&2
    return 1
}

if [ "$DEPLOY" -eq 1 ]; then
    echo "==> Updating on phone..."
    if phone_once "$APPDEPLOY /update \"$APPX_WIN\" /targetdevice:de"; then
        echo "==> Launching..."
        phone "$APPDEPLOY /launch $PRODUCT_ID /targetdevice:de"
        echo "==> Deploy complete."
        echo "Done."
        exit 0
    fi
    echo "    update failed; reinstalling"
    echo "==> Saving app data from phone..."
    ssh "$VM_HOST" "rmdir /s /q $STATE_TMP 2>NUL & mkdir $STATE_TMP" >/dev/null
    if phone "$ISETOOL ts de $PRODUCT_ID $STATE_TMP" &&
       ssh "$VM_HOST" "if exist $STATE_TMP\\IsolatedStore\\phoenicia_kv.dat (echo yes)" | grep -q yes; then
        ssh "$VM_HOST" "rmdir /s /q $STATE_DIR 2>NUL & move $STATE_TMP $STATE_DIR" >/dev/null
        echo "    saved to $STATE_DIR"
    else
        echo "    nothing saved (app not installed or no data); keeping previous $STATE_DIR"
    fi
    # Logs and diagnostic dumps are regenerated each run; don't push them back
    # (megabytes of them make the restore fail over the flaky link).
    ssh "$VM_HOST" "del /q $STATE_DIR\\IsolatedStore\\*.txt $STATE_DIR\\IsolatedStore\\*.bmp 2>NUL" >/dev/null || true

    echo "==> Installing on phone..."
    phone "$APPDEPLOY /install \"$APPX_WIN\" /targetdevice:de"

    if ssh "$VM_HOST" "if exist $STATE_DIR\\IsolatedStore\\phoenicia_kv.dat (echo yes)" | grep -q yes; then
        echo "==> Restoring app data..."
        phone "$ISETOOL rs de $PRODUCT_ID $STATE_DIR\\IsolatedStore"
    fi

    echo "==> Launching..."
    phone "$APPDEPLOY /launch $PRODUCT_ID /targetdevice:de"
    echo "==> Deploy complete."
fi

echo "Done."
