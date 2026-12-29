# marble-device-support

Mainline Linux hardware support layer for **Xiaomi Poco F5 / Redmi Note 12 Turbo** (`xiaomi-marble`, SM7475 / Snapdragon 7+ Gen 2).

## Contents

- **ALSA UCM2 & WirePlumber**: Screen-oriented stereo speakers, WCD9385 3.5 mm headset, internal stereo mics, and voice call routing.
- **Camera bridge**: `marble-camera.service` supervising four on-demand libcamera-to-V4L2 loopbacks with WirePlumber policies.
- **udev rules**:
  - `60-marble-storage.rules`: UFS scheduler tuning.
  - `61-marble-gpu.rules`: Adreno 725 autosuspend and devfreq floor.
  - `camera/udev/72-marble-camera.rules`: Loads loopbacks and starts `marble-camera.service`.
  - `80-marble-bluetooth.rules`: Triggers `marble-bt-addr@` to set the WCN6855 BT address from the modem.
  - `81-libssc-xiaomi-marble.rules`: SSC accelerometer mount matrix.
  - `90-iio-sensor-proxy-ssc-accel-proximity.rules`: Enables SSC accelerometer/proximity in `iio-sensor-proxy`.
  - `90-marble-internal-storage.rules`: Hides non-Linux UFS partitions from udisks.
- **Services & daemons**:
  - `marble-wayland-transform` / `marble-speaker-rotation`: Tracks the built-in Wayland display orientation and swaps PipeWire speaker channels to match.
  - `marble-touchboost`: Boosts CPU floor during `/dev/input` touch events.
  - `marble-compositor-boost`: Sets `uclamp.min` (512) for `phoc`, `kwin_wayland`, and `gnome-shell`.
  - `marble-hardware-tuning`: Boot-time interconnect and GPU devfreq sysfs tuning.
  - `marble-panel-on`: Framebuffer disable/enable cycle for initramfs-less boots.
  - `marble-mac-restore` / `marble-bt-addr@`: Restores factory WLAN MAC before `ath11k_pci` loads; sets BT public address from modem.
  - `marble-ims-enable` / `marble-imsctl` (`WITH_IMS=1`): Enables VoLTE / SMS over IMS via QMI IMSS.
- **systemd drop-ins**:
  - `sleep.conf.d/30-marble.conf`: Uses `s2idle`.
  - `ModemManager.service.d/60-marble-suspend.conf`: Quick suspend/resume across wake.
  - `hexagonrpcd.service.d/60-marble.conf` (replaces `hexagonrpcd-sdsp.service.d/` during `make install`): Points `hexagonrpcd_fw_dir` to `/usr/share/qcom/hexagonfs/` with `Restart=always`.
  - `iio-sensor-proxy.service.d/60-marble-sensors.conf` & `70-marble-restart.conf`: Binds SSC sensors (retargeted to `hexagonrpcd.service` during `make install`).
  - `81voltd.service.d/60-marble-qrtr.conf` (`WITH_IMS=1`): QRTR ordering for `81voltd`.
- **Config**: `environment/90-xiaomi-marble.conf` (GTK4/Wayland), `sysctl/99-marble-vm.conf` (zram dirty-page tuning).

## Build and Install

The display and speaker rotation services require the systemd, Wayland client and PipeWire development headers. On Debian, the PipeWire headers are in `libpipewire-0.3-dev`. The camera bridge also requires GLib and GStreamer app/video headers.

```bash
make
sudo make install PREFIX=/usr
```

Optional flags (default `0`):
- `WITH_IMS=1`: Builds `marble-imsctl` and `marble-ims-enable.service` (needs `qmi-glib >= 1.39.1`, `qrtr-glib`, `gio-2.0`, `glib-2.0`).
- `WITH_HEADSET_HIRES=1`: Installs optional 24-bit / 192 kHz WirePlumber headphone config.
- `WITH_FINGERPRINT=1`: Builds and installs the FPC 1540 diagnostic helper.

After installing on an active session, run `systemctl --user restart wireplumber`.

### Enabling Services

Debian enables the user units automatically. For manual installs:

```bash
sudo systemctl enable marble-panel-on.service marble-hardware-tuning.service marble-touchboost.service marble-compositor-boost.service
systemctl --user enable --now marble-wayland-transform.service marble-speaker-rotation.service
```

When upgrading manually from the old camera-only unit, run `systemctl --user disable --now marble-camera-rotation.service` first, then close camera apps and run `sudo systemctl try-restart marble-camera.service`.

## Hardware Notes

### Orientation & Stereo Speakers

On Wayland, [marble-wayland-transform](https://www.google.com/search?q=src%2Fmarble-wayland-transform.c) tracks the `DSI-` output (or sole output) and broadcasts quarter-turn changes over `$XDG_RUNTIME_DIR/marble-rotation/transform` to [marble-rotation](https://www.google.com/search?q=src%2Fmarble-rotation.c) clients.

- **Speakers**: Swaps L/R on the HiFi sink via PipeWire AudioConvert (`libspa-0.2-modules` on Debian). Left plays from the top speaker (portrait), bottom (inverted), or physical left (landscape). Headphones, Bluetooth, mics, and calls keep normal routing. Direct ALSA bypasses the filter.
- **Override**: Stop `marble-speaker-rotation.service` to restore hardware L/R order; stop `marble-wayland-transform.service` to lock both clients to portrait.

### Cameras

Each lens exposes one V4L2 node and one PipeWire source (default: 1080p YUYV). Portrait sizes shown below with `marble-device-support 1.1` / `linux-xiaomi-marble 7.4.0+marble8` (swap W×H in landscape; dual-rate modes default to the higher rate):

| Camera | Sensor | Device | 1080p | 4K (2160×3840) | Full res (30 fps) |
| --- | --- | --- | --- | --- | --- |
| Rear Ultrawide | IMX355 | `/dev/video40` | 30/60 fps | — | 2464×3272 |
| Front | S5K3P9 | `/dev/video41` | 30/60 fps | 30/45 fps | 3456×4600 |
| Rear Macro | GC02M1 | `/dev/video42` | 30 fps | — | 1200×1592 |
| Rear Main | OV64B40 | `/dev/video43` | 30/60 fps | 30/60 fps | 3472×4616 |

- Front camera also provides **1692×3008 @ 30/60 fps** (no 4K60; 4K45 uses 4096×2304 crop, 4K30 uses 4608×2592). Use the unflipped GRBG S5K3P9 driver (`7.3.9+marble4+`).
- Main camera (`OV64B40`) uses 4624×2608 for 4K60 and defaults to continuous autofocus via GT9764 (`focus_absolute` 360–720, Debian libcamera `0.8.0-4+marble11+` / Ubuntu `0.7.0-1ubuntu2+marble9+`); other lenses are fixed focus.
- Frame rate selection requires Marble libcamera `0.8.0-4+marble12+` (Debian) or `0.7.0-1ubuntu2+marble10+` (Ubuntu). Check live modes with `v4l2-ctl -d /dev/video41 --list-formats-ext` (or `/dev/video43`).
- Rotation/scaling/YUYV conversion runs via GStreamer GL (`gstreamer1.0-gl`) with software fallback. Idle cameras follow Wayland rotation; WirePlumber refreshes the node when orientation swaps dimensions. Direct `cam`/`qcam`/Plasma Camera bypass the loopback.

Credits: LazyBonesLZY (front/macro), dianqk ([OV64B40](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fdianqk%2Fnixos-android-devices%2Fblob%2F17f4a785e2737d4635d2bf55369e519a635bde49%2Fpkgs%2Flinux-kernel%2Fsm7475%2Fmarble%2FPATCHES.md%23cameras)), bluseliu50 & yzddmr6 (on-demand V4L2 bridge; see [camera/COPYING](https://www.google.com/search?q=camera%2FCOPYING)).

### Audio & Cellular Calls

- **Mics**: 48 kHz stereo (`ADC1`/`ADC4`, top=L, bottom=R in all orientations); auto-switches to 3.5 mm headset mic.
- **Wired audio**: Requires `WCD Playback` on `RX_CODEC_DMA_RX_0`, RX0 graph in `SM8475-Xiaomi-Marble-tplg.bin`, and MBHC threshold matched to `MICBIAS2` (tested: 2.75 V bias / 2.6 V threshold). PCM 0 = speakers, PCM 1 = headphones, PCM 2 = capture (2 ch). Baseline: `S16_LE`, 48 kHz stereo.
- **Optional 24-bit / 192 kHz headphones**: Install with `WITH_HEADSET_HIRES=1` (needs RX0 format passthrough, 192 kHz CodecDMA DAI, LSB-aligned Q23 `S24_LE`, and MM2 topology support). To revert, delete `/usr/share/wireplumber/wireplumber.conf.d/99-marble-headset-hires.conf` and restart WirePlumber.
- **Calls**: On Debian install `plasma-dialer`, `spacebar`, and Marble `callaudiod` (`0.1.99-1+marble3`). Requires Marble hostless voice driver, LPASS TX tracking `DEC1`/`DEC3`, `AW88263S` wake restore, and the AudioReach profile downloaded once via `sudo /usr/lib/NetworkManager/dispatcher.d/90-marble-voice-profile` (source: [Halhadus/marble-call-audio](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2FHalhadus%2Fmarble-call-audio%2Ftree%2F8016413cda4f8acf340754ce3d09251fa37e12da)). Verify with `alsaucm -c hw:0 list _verbs` and `amixer -c 0 cget name='Voice Call Switch'`.

### Fingerprint (FPC 1540)

Contact detection and enrollment challenge rotation only (enrollment/matching/unlock not implemented; Goodix 3626 unsupported). Requires FPC driver, `/dev/tee0`, read-only `modem_a` firmware, `libminkadaptor` 1.2.9, and `TEE_IMPL_ID_QTEE` headers.

```bash
make marble-fpc-sensor && sudo make install-fingerprint
sudo marble-fpc-test
sudo marble-fpc-test --check-enrollment-challenge
```

`libfprint` invokes `/usr/libexec/marble-fpc-sensor --session /run/marble/fingerprint/firmware/image` (newline-delimited pipes; prints `READY` once locked on chip `0x18`; errors return `ERROR <errno>`): `WAIT` (`ARMED` → `TOUCH`), `WATCH` (`ARMED` → `PRESENT`/`ABSENT`), `CANCEL` (`ERROR 125`), `CLOSE` (`OK`).

Credits: LazyBonesLZY ([kernel port](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2FLazyBonesLZY%2Flinux-marble%2Fcommit%2F07d993a17b11f0da3d8d942f228e6ddc20341867)), Aleksej Makarov & Henrik Tillman (FPC driver), ianchb ([QSEECom header](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fianchb%2Fxiaomi-sheng-fingerprint%2Fblob%2F76e7301163b0e708f609c9864b3e5833e9f57402%2Fbackend%2Finclude%2Ffpc_qtee_compat.h)), Qualcomm ([libminkadaptor](https://www.google.com/search?q=https%3A%2F%2Fgithub.com%2Fqualcomm%2Fminkipc%2Ftree%2Fce145804d9e994e0a7913f8d224d52e84bce6608%2Flibminkadaptor)).

## License

- **Base repository**: `GPL-2.0-or-later` / `MIT` (see file headers and [debian/copyright](https://www.google.com/search?q=debian%2Fcopyright)).
- **Voice call UCM** (`alsa/ucm2/Qualcomm/sm8450/xiaomi-marble/VoiceCall.conf`): `GPL-2.0-only` (from `Halhadus/marble-call-audio`).
- **Camera** (`camera/`): `MIT` ([camera/COPYING](https://www.google.com/search?q=camera%2FCOPYING)).
- **Fingerprint** (`fingerprint/`): `MIT` ([COPYING](https://www.google.com/search?q=fingerprint%2FCOPYING), [LICENSE](https://www.google.com/search?q=fingerprint%2FLICENSE)); `fpc_qtee_compat.h` is `Apache-2.0` ([NOTICE](https://www.google.com/search?q=fingerprint%2FNOTICE)).
- **Display orientation & speaker rotation** (`src/marble-wayland-transform.c`, `src/marble-rotation.c`, `src/marble-rotation.h`, `audio/marble-speaker-rotation.c`, `systemd/marble-wayland-transform.service`, `systemd/marble-speaker-rotation.service`): © 2026 GhfunNiHe, [LicenseRef-MITNC-1.1](https://www.google.com/search?q=LICENSES%2FLicenseRef-MITNC-1.1.txt) (source-available). Include its full text when redistributing these components or binaries linking the shared client.
