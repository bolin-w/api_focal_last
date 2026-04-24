# Session Notes

## PCM Conversion

Added reusable batch conversion scripts:

- `./convert_pcm_to_wav.sh`
  - Default input: `batch_out`
  - Default output: `batch_out/wav`
  - Default format: `s16le`, `16000 Hz`, mono

- `./convert_pcm_to_mp3.sh`
  - Default input: `batch_out`
  - Default output: `batch_out/mp3`
  - Default format: `s16le`, `16000 Hz`, mono
  - Default bitrate: `128k`

Current outputs already generated:

- WAV files in `batch_out/wav/`
- MP3 files in `batch_out/mp3/`

Examples:

```bash
./convert_pcm_to_wav.sh
./convert_pcm_to_mp3.sh
```

## VMware Drag-and-Drop Fix

Problem investigated:

- Ubuntu 20.04 guest in VMware could not drag files to Windows 11 host.

Findings during this session:

- Session type is `X11`, not `Wayland`
- `open-vm-tools` and `open-vm-tools-desktop` are installed
- `vmblock-fuse` mount is present
- `open-vm-tools.service` is running
- The likely issue was missing VMware desktop integration startup in the user graphical session

Persistent fix applied:

- Updated `/home/rose/.xprofile` to start `vmware-user-suid-wrapper` automatically for X11 login sessions when needed

Relevant file:

- `/home/rose/.xprofile`

Next step if drag-and-drop still fails:

1. Log out of the Ubuntu desktop and log back in, or reboot the VM
2. In VMware settings, confirm:
   - `Enable drag and drop`
   - `Enable copy and paste`

## Notes

- No sensitive credentials were stored in this file.
