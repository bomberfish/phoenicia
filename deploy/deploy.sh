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

    # Copy to correct locations
    ssh "$VM_HOST" "powershell -Command \"
        \$src = 'C:\\tmp\\phoenicia_sync'
        \$dst = 'C:\\phoenicia\\src'
        Get-ChildItem \$src -File | ForEach-Object {
            \$name = \$_.Name
            \$ext = \$_.Extension
            if (\$ext -eq '.c' -or \$ext -eq '.cpp' -or \$ext -eq '.h') {
                # Find matching destination
                \$targets = Get-ChildItem \$dst -Recurse -Filter \$name -File
                foreach (\$t in \$targets) {
                    Copy-Item \$_.FullName \$t.FullName -Force
                    Write-Host ('  synced: ' + \$name)
                }
            }
        }
        echo 'Sync complete.'
    \""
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
if [ "$DEPLOY" -eq 1 ]; then
    echo "==> Deploying to phone via AppDeployCmd..."
    ssh "$VM_HOST" "\"C:\\Program Files (x86)\\Microsoft SDKs\\Windows Phone\\v8.1\\Tools\\AppDeploy\\AppDeployCmd.exe\" /installlaunch \"C:\\phoenicia\\AppPackages\\WPDiscord\\WPDiscord_1.0.0.0_ARM_Debug_Test\\$APPX_NAME\" /targetdevice:de 2>&1"
    echo "==> Deploy complete."
fi

echo "Done."
