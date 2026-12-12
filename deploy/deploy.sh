#!/bin/bash
# Phoenicia deploy script: build on VM, fetch appx to Mac, optionally deploy
set -euo pipefail

VM_HOST="builder@192.168.87.33"
VM_SRC="C:\\phoenicia"
MSBUILD='"C:\Program Files (x86)\MSBuild\12.0\Bin\MSBuild.exe"'
APPDEPLOY='"C:\Program Files (x86)\Microsoft SDKs\Windows Phone\v8.1\Tools\AppDeploy\AppDeployCmd.exe"'
VCXPROJ="$VM_SRC\\WPDiscord.vcxproj"
APPX_DIR="$VM_SRC\\AppPackages\\WPDiscord\\WPDiscord_1.0.0.0_ARM_Debug_Test"
APPX_NAME="WPDiscord_1.0.0.0_ARM_Debug.appx"
LOCAL_OUT="$(dirname "$0")/../build"

SKIP_BUILD=0
SKIP_SYNC=0
DEPLOY=0

for arg in "$@"; do
    case "$arg" in
        --skip-build) SKIP_BUILD=1 ;;
        --skip-sync)  SKIP_SYNC=1 ;;
        --deploy)     DEPLOY=1 ;;
        --help|-h)
            echo "Usage: deploy.sh [--skip-build] [--skip-sync] [--deploy]"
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
    for dir in bridge host renderer platform shim test; do
        if [ -d "src/$dir" ]; then
            scp -r src/$dir/* "$VM_HOST:C:\\tmp\\phoenicia_sync\\" 2>/dev/null || true
        fi
    done

    # Copy each file over the same-named one under C:\phoenicia\src. This
    # must stay on one line: cmd.exe (the VM's ssh shell) ends the command
    # at the first newline, which silently skipped the whole copy.
    ssh "$VM_HOST" "powershell -Command \"Get-ChildItem C:\\tmp\\phoenicia_sync -File | Where-Object { @('.c','.cpp','.h','.inc') -contains \$_.Extension } | ForEach-Object { \$s=\$_; Get-ChildItem C:\\phoenicia\\src -Recurse -Filter \$s.Name -File | ForEach-Object { if ((Get-FileHash \$s.FullName).Hash -ne (Get-FileHash \$_.FullName).Hash) { Copy-Item \$s.FullName \$_.FullName -Force; Write-Host ('  synced: ' + \$_.FullName) } } }; echo 'Sync complete.'\"" | tr -d '\r'
fi

# Step 2: Build
if [ "$SKIP_BUILD" -eq 0 ]; then
    echo "==> Building on VM..."
    ssh "$VM_HOST" "$MSBUILD $VCXPROJ /p:Configuration=Debug /p:Platform=ARM /v:minimal 2>&1" | tail -15
    echo "==> Build complete."
fi

# Step 3: Fetch appx to Mac
echo "==> Fetching appx..."
REMOTE_APPX="C:/phoenicia/AppPackages/WPDiscord/WPDiscord_1.0.0.0_ARM_Debug_Test/$APPX_NAME"
scp "$VM_HOST:$REMOTE_APPX" "$LOCAL_OUT/$APPX_NAME"
echo "==> Saved to $LOCAL_OUT/$APPX_NAME"
ls -lh "$LOCAL_OUT/$APPX_NAME"

# Step 4: Deploy to phone (requires USB forwarded to VM)
#
# Reinstalling wipes the app's LocalFolder (login token, storage, db), and
# /update fails with 0x81030137, so the app data is snapshotted before the
# install and restored after it. The snapshot stays on the VM in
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

if [ "$DEPLOY" -eq 1 ]; then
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
    phone "$APPDEPLOY /install \"C:\\phoenicia\\AppPackages\\WPDiscord\\WPDiscord_1.0.0.0_ARM_Debug_Test\\$APPX_NAME\" /targetdevice:de"

    if ssh "$VM_HOST" "if exist $STATE_DIR\\IsolatedStore\\phoenicia_kv.dat (echo yes)" | grep -q yes; then
        echo "==> Restoring app data..."
        phone "$ISETOOL rs de $PRODUCT_ID $STATE_DIR\\IsolatedStore"
    fi

    echo "==> Launching..."
    phone "$APPDEPLOY /launch $PRODUCT_ID /targetdevice:de"
    echo "==> Deploy complete."
fi

echo "Done."
