# Phoenicia Deployment: Mac → Lumia 1020

## Setup

- **Build VM**: Windows 8.1 Pro, QEMU on ares (192.168.87.33), SSH: `builder@192.168.87.33`
- **Phone**: Lumia 1020, WP8.1, interop+developer-unlocked (WPInternals)
- **Phone USB**: Connected to Mac
- **Deploy tool**: `AppDeployCmd.exe` on the VM at:
  `C:\Program Files (x86)\Microsoft SDKs\Windows Phone\v8.1\Tools\AppDeploy\AppDeployCmd.exe`

## Deployment Options

### Option A: USB passthrough via usbipd (Recommended)

Forward the Lumia's USB from Mac to ares via USB/IP, then deploy from the VM.

**One-time setup on Mac:**
```bash
# Install usbip tools
brew install usbip  # or build from https://github.com/jiegec/usbip

# Share the Lumia device
usbipd list            # Find the Lumia (look for Nokia/Microsoft VID)
usbipd bind --busid=X  # Share it
```

**One-time setup on ares (Linux host):**
```bash
# Forward USB from Mac to Windows VM via QEMU
# Add -device usb-host,vendorid=0x0421,productid=XXXX to QEMU args
# (Nokia VID=0x0421 for Lumia 1020)
```

**Deploy:**
```bash
./deploy/deploy.sh
```

### Option B: Physical USB to ares

Move the Lumia's USB cable to ares directly (if ares has physical USB ports).
Then USB passthrough from QEMU host to Windows VM guest.

### Option C: WiFi/IP deploy (requires phone-side setup)

WP8.1's AppDeployCmd requires USB. For IP deployment:
1. Use the interop-unlock root to install a deployment agent on the phone
2. Push appx over the network
3. Trigger installation via the agent

This is complex but avoids USB forwarding entirely.

### Option D: MTP file push + on-device install

1. Push .appx to phone storage via MTP from Mac
2. Use an interop-unlocked installer app on the phone

**MTP from Mac:**
```bash
# Install FUSE-based MTP
brew install libmtp
mtp-detect              # Verify phone is detected
mtp-sendfile WPDiscord.appx /Phone/Downloads/
```

**On phone:** Use an interop-unlocked file manager to trigger APPX installation.

## Quick Deploy Script

The `deploy.sh` script handles: build on VM → fetch appx to Mac → (future: push to phone)

```bash
./deploy/deploy.sh          # Build + fetch
./deploy/deploy.sh --skip-build  # Just fetch last build
```
