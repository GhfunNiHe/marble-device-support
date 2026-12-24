# marble-device-support

Distribution-agnostic hardware support layer for the **Xiaomi Poco F5 / Redmi Note 12 Turbo** (`xiaomi-marble`, Qualcomm Snapdragon 7+ Gen 2 / SM7475) running mainline Linux.

## Contents

* **ALSA UCM2 & WirePlumber**: Stereo speakers, WCD9385 3.5 mm headphones/headset, internal stereo microphones, and voice call routing with automatic profile/port selection.
* **Camera bridge**: One system service supervises four on-demand libcamera-to-V4L2 loopback bridges, with Wayland screen-orientation tracking and WirePlumber rules for desktop apps.
* **udev rules**:
  * `60-marble-storage.rules`: UFS scheduler tuning.
  * `61-marble-gpu.rules`: Adreno 725 autosuspend delay and devfreq floor.
  * `camera/udev/72-marble-camera.rules`: Loads the loopbacks and starts the shared camera service when a sensor appears.
  * `80-marble-bluetooth.rules`: Triggers `marble-bt-addr@` to configure the onboard WCN6855 Bluetooth address from the modem.
  * `81-libssc-xiaomi-marble.rules`: Accelerometer mount matrix for SSC sensors.
  * `90-iio-sensor-proxy-ssc-accel-proximity.rules`: Enables SSC accelerometer and proximity sensors in `iio-sensor-proxy`.
  * `90-marble-internal-storage.rules`: Hides non-Linux UFS partitions (Android, firmware, persist, modem) from udisks.
* **Services & Daemons**:
  * `marble-touchboost`: C daemon monitoring `/dev/input` to boost the CPU frequency floor during touch input.
  * `marble-compositor-boost`: Sets `uclamp.min` (512) for Wayland compositors (`phoc`, `kwin_wayland`, `gnome-shell`).
  * `marble-hardware-tuning`: Boot-time sysfs tuning (interconnect, GPU devfreq).
  * `marble-panel-on`: Framebuffer refresh cycle for boots without an initramfs.
  * `marble-mac-restore`: Stages the factory WLAN MAC before loading `ath11k_pci`.
  * `marble-bt-addr@`: Sets the onboard Bluetooth controller's public address from the modem.
  * `marble-ims-enable` / `marble-imsctl` (`WITH_IMS=1`): Enables IMS (VoLTE / SMS over IMS) via QMI IMSS.
* **systemd drop-ins**:
  * `sleep.conf.d/30-marble.conf`: Uses suspend-to-idle (`s2idle` / `freeze`).
  * `ModemManager.service.d/60-marble-suspend.conf`: Uses quick suspend/resume to keep the modem visible across wake.
  * `hexagonrpcd-sdsp.service.d/60-marble-registry.conf`: Points the sensor registry to `/usr/share/qcom` (retargeted to `hexagonrpcd.service` during `make install`).
  * `iio-sensor-proxy.service.d/60-marble-sensors.conf`: Binds `iio-sensor-proxy` to SSC sensor devices.
* **System config**: `environment/90-xiaomi-marble.conf` (GTK4/Wayland) and `sysctl/99-marble-vm.conf` (zram dirty-page tuning).

## Building and Installation

Requires the GStreamer app/video, systemd, and Wayland client development headers.

```bash
make
sudo make install PREFIX=/usr
```

Optional build flags (all default to `0`):

* `WITH_IMS=1`: Build and install `marble-imsctl` and `marble-ims-enable.service` (requires `qmi-glib >= 1.39.1`, `qrtr-glib`, `gio-2.0`, `glib-2.0`).
* `WITH_HEADSET_HIRES=1`: Install the optional 24-bit / 192 kHz WirePlumber headphone rule (see below).
* `WITH_FINGERPRINT=1`: Build and install the FPC 1540 diagnostic helper (see below).

On an existing desktop session, run `systemctl --user restart wireplumber` after installing to pick up the audio and camera policies.

### Enabling Services (systemd)

```bash
sudo systemctl enable marble-panel-on.service
sudo systemctl enable marble-hardware-tuning.service
sudo systemctl enable marble-touchboost.service
sudo systemctl enable marble-compositor-boost.service
systemctl --user enable --now marble-camera-rotation.service
```

`marble-panel-on.service` is required when booting without an initramfs; the `msm` DRM driver leaves the panel black until it goes through a disable/enable cycle before the display manager starts.

## Hardware Notes

### Cameras

The V4L2 and PipeWire bridges default to `1080×1920` YUYV for all four cameras. The rear main and ultrawide use their `1920×1080` sensor modes and advertise 60 fps. The front and macro use their native modes scaled to fit the portrait frame and advertise 30 fps. The bridge preserves the source aspect ratio by adding borders as needed.

Measured through PipeWire on Marble with `marble-device-support 1.0.0-49`, kernel `7.3.9+marble5`, and libcamera `0.8.0-4+marble8`.

| Camera | Sensor | V4L2 device | 1080p measured fps | Full-mode output | Full measured fps |
| --- | --- | --- | --- | --- | --- |
| Marble Rear Ultrawide | Sony IMX355 | `/dev/video40` | 42–61 | 2464×3272 | 20.5 |
| Marble Front | Samsung S5K3P9 | `/dev/video41` | about 30 | 1728×2296 | 30.4 |
| Marble Rear Macro | GalaxyCore GC02M1 | `/dev/video42` | 29–30 | 1200×1592 | 30.1 |
| Marble Rear Main | OmniVision OV64B40 | `/dev/video43` | 58–60 | 3472×4616 | 9.1 |

Full mode uses the highest resolution each sensor driver and the software ISP currently expose. OV64B40 uses its 16-megapixel binned mode. Each camera keeps its node name and exposes one format at a time.

1. Close camera clients. Open `sudo systemctl edit marble-camera.service` and add `Environment=MARBLE_CAMERA_MODE=full` under `[Service]`.
2. Stop WirePlumber with `systemctl --user stop wireplumber`, then restart the bridge with `sudo systemctl restart marble-camera.service`.
3. Check the formats with `v4l2-ctl -d /dev/video40 --get-fmt-video` and the other device numbers in the table. Then run `systemctl --user start wireplumber`. Starting WirePlumber after the bridge is ready lets it discover the capture nodes.

Set `MARBLE_CAMERA_MODE=1080p` and repeat the restarts to restore the defaults. An existing `MARBLE_MAIN_CAMERA_MODE=full` setting still applies to the main camera if `MARBLE_CAMERA_MODE` is unset.

Direct libcamera capture exposes two tested OV64B40 sensor modes. The highest tested mode is `4624×3472` RAW10 at 30.08 fps. The `1920×1080` RAW10 mode delivered 59.998 fps. Software ISP output measured 20.75 fps and 56.6 fps respectively. The driver currently exposes the binned 16-megapixel mode as its highest resolution. The sensor's full pixel-array mode is outside the current driver mode table.

The GT9764 lens is exposed through V4L2 `focus_absolute`, and libcamera 0.8.0+marble8 exposes continuous and single-shot autofocus controls for the main camera. A real autofocus scan moved DAC positions 306 through 434 and returned to 370. Its contrast measurements stayed within 5 percent, so that run ended in `AfStateFailed` and did not confirm optical focus. A high-contrast target is required to verify the focal range and near/far sharpness.

* In a Wayland session, the four processed cameras follow the built-in display orientation. The fixed V4L2 frame size remains unchanged, so landscape frames are aspect-preserving letterboxed. Without an active Wayland session, outputs use their normal portrait orientation.
* To keep a portrait view while the display is rotated, stop `marble-camera-rotation.service` in the user systemd manager. Start it again to resume screen-following. The service restarts after a Wayland compositor disconnects.
* WirePlumber publishes the processed loopbacks and hides the unadjusted libcamera nodes from desktop camera pickers. In GNOME Snapshot 51, open **Select Camera** beside the shutter button to choose among the four cameras. Direct `cam` and `qcam` access remains available after closing applications that use the loopbacks.
* The rear main camera requires a kernel with OV64B40 enabled (otherwise `/dev/video43` stays output-only).
* For an upright front camera, pair this bridge with the unflipped GRBG S5K3P9 driver (`linux-xiaomi-marble` `7.3.9+marble4` or later).
* udev starts `marble-camera.service`. One multi-call executable runs the supervisor, one worker per registered camera, and the Wayland user service. Each worker releases its sensor when the last reader disconnects.
* The orientation service adjusts the processed V4L2 loopbacks. Plasma Camera 26.08.2 opens the sensor directly through libcamera. In the device test it opened the S5K3P9 front camera at `2296×1728` and continued submitting preview frames with the same 90° rotation to Qt as KDE cycled through all four screen orientations.
* On Debian, `linux-xiaomi-marble` ships `v4l2loopback` and `marble-device-support` pulls in the required GStreamer plugins.

Credits: LazyBonesLZY (front/macro sensor ports), dianqk ([OV64B40 patches](https://github.com/dianqk/nixos-android-devices/blob/17f4a785e2737d4635d2bf55369e519a635bde49/pkgs/linux-kernel/sm7475/marble/PATCHES.md#cameras)), and bluseliu50 / yzddmr6 for the on-demand V4L2 bridge design (see [camera/COPYING](camera/COPYING)).

### Built-in microphones

Captures stereo at 48 kHz (top mic on left, bottom mic on right, matching speaker orientation). The device tree supplies `MIC BIAS4` to `AMIC5` and assigns separate SoundWire ports to `ADC1` and `ADC4`. Plugging in a 3.5 mm headset with a microphone switches capture automatically.

### Cellular calls

On Debian, install `plasma-dialer`, `spacebar`, and the Marble build of `callaudiod` (`0.1.99-1+marble3`) for speakerphone switching. Handset calls use the front earpiece; speakerphone uses both loudspeakers; both use the primary microphone.

Requirements:

* Marble hostless voice driver and an LPASS TX driver tracking `DEC1` and `DEC3` independently (if subsequent calls are silent with `voice backend TX requires two channels`, update the TX driver).
* `AW88263S` driver that restores amplifier config on wake so the bottom speaker stays muted in handset mode.
* Online once to fetch the AudioReach profile for `ADSP.HT.5.7-01183-WAIPIO-1` into `/lib/firmware/qcom/marble-voice-active.bin` (SHA-256 verified). To trigger it manually:
  ```bash
  sudo /usr/lib/NetworkManager/dispatcher.d/90-marble-voice-profile
  ```
  Source: [Halhadus/marble-call-audio](https://github.com/Halhadus/marble-call-audio/tree/8016413cda4f8acf340754ce3d09251fa37e12da).

Quick check: `alsaucm -c hw:0 list _verbs` should list `HiFi` and `Voice Call`; during a call, `amixer -c 0 cget name='Voice Call Switch'` should report `on`.

### Wired audio requirements

The UCM profile requires a matching kernel DTB and AudioReach topology:

* `WCD Playback` DAI link on `RX_CODEC_DMA_RX_0` with WCD headphone DAPM routes.
* RX0 playback graph in `SM8475-Xiaomi-Marble-tplg.bin` alongside the TDM speaker and TX3 capture graphs.
* MBHC headset threshold matched to `MICBIAS2` (tested: 2.75 V bias with 2.6 V threshold; the 1.7 V reference value misclassifies mic headsets as line-out).

Routing & formats: PCM 0 = speakers, PCM 1 = headphones, PCM 2 = capture (2 channels required even though the headset mic is mono on channel 0). Verified baseline is `S16_LE`, 48 kHz, stereo. On kernels with linked speaker volume, the desktop slider controls both amplifiers up to the kernel's gain limit; older kernels use fixed speaker gains with software volume.

### Optional 24-bit / 192 kHz headphones

Install with `sudo make WITH_HEADSET_HIRES=1 PREFIX=/usr install` (WirePlumber 0.5) and run `systemctl --user restart wireplumber`. Requires:

* RX0 preserves the negotiated format/rate (instead of forcing S16/48) and its CodecDMA DAI advertises 192 kHz.
* AudioReach PCM/SHM messages describe ALSA `S24_LE` as 24 valid bits in a 32-bit container (LSB-aligned, Q23), not packed 24-bit.
* MM2 playback topology permits `S24_LE` at 192 kHz (speaker and capture graphs unchanged).

Lower-rate streams are resampled for headphone output; speakers and microphones keep their own formats. Installing without `WITH_HEADSET_HIRES=1` does not remove an existing config—delete `/usr/share/wireplumber/wireplumber.conf.d/99-marble-headset-hires.conf` and restart WirePlumber before reverting to a kernel/topology without hi-res support.

### Side fingerprint sensor (FPC 1540)

Supports finger-contact detection and enrollment challenge rotation tests via the stock `fpcmar` trusted application. Enrollment, matching, and desktop unlock are not yet implemented (Goodix 3626 requires a different userspace client).

Requirements: FPC kernel driver, QTEE at `/dev/tee0`, stock firmware on `modem_a` (mounted read-only during use), `libminkadaptor` 1.2.9 with pkg-config metadata, and Linux UAPI headers defining `TEE_IMPL_ID_QTEE`.

```bash
make marble-fpc-sensor
sudo make install-fingerprint
sudo marble-fpc-test                              # touch/release test (4 min timeout)
sudo marble-fpc-test --check-enrollment-challenge # verifies distinct nonzero challenges
```

#### libfprint helper protocol

`libfprint` claims the sensor by spawning `/usr/libexec/marble-fpc-sensor --session /run/marble/fingerprint/firmware/image` (firmware already mounted read-only) over two pipes. It prints `READY` once it holds the device lock and verifies chip model `0x18` (clearing the factory info buffer). Commands and replies are newline-delimited; errors are `ERROR <errno>`, and diagnostics go to stderr.

| Command | Reply |
| --- | --- |
| `WAIT` | `ARMED`, then `TOUCH` when finger presence is confirmed. |
| `WATCH` | `ARMED` once, then `PRESENT` / `ABSENT` on contact and lift-off. |
| `CANCEL` | Completes an active wait with `ERROR 125` (`ECANCELED`); keeps the claim open. |
| `CLOSE` | `OK` after powering down and releasing the claim (closing stdin also releases it). |

> **Note:** On Debian forky arm64, `fprintd 1.94.5-4+b2` fails with a broken pipe when claiming the reader after suspend (worked around locally by initializing `sleep_inhibit_fd = -1` in `fprint_manager_init()`).

Credits: LazyBonesLZY ([kernel port](https://github.com/LazyBonesLZY/linux-marble/commit/07d993a17b11f0da3d8d942f228e6ddc20341867)), Aleksej Makarov & Henrik Tillman (FPC driver), ianchb ([QSEECom header](https://github.com/ianchb/xiaomi-sheng-fingerprint/blob/76e7301163b0e708f609c9864b3e5833e9f57402/backend/include/fpc_qtee_compat.h)), and Qualcomm ([libminkadaptor](https://github.com/qualcomm/minkipc/tree/ce145804d9e994e0a7913f8d224d52e84bce6608/libminkadaptor)).

## License

GPL-2.0-or-later / MIT (see individual file headers).
