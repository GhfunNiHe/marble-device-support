# marble-device-support

Distribution-agnostic hardware support layer for the **Xiaomi Poco F5 / Redmi Note 12 Turbo** (`xiaomi-marble`, Qualcomm Snapdragon 7+ Gen 2 / SM7475) running mainline Linux.

## Contents

* **ALSA UCM2 & WirePlumber**: Stereo speakers that follow the screen orientation, WCD9385 3.5 mm headphones/headset, internal stereo microphones, and voice call routing with automatic profile/port selection.
* **Camera bridge**: One system service supervises four on-demand libcamera-to-V4L2 loopback bridges, with WirePlumber rules for desktop apps.
* **udev rules**:
  * `60-marble-storage.rules`: UFS scheduler tuning.
  * `61-marble-gpu.rules`: Adreno 725 autosuspend delay and devfreq floor.
  * `camera/udev/72-marble-camera.rules`: Loads the loopbacks and starts the shared camera service when a sensor appears.
  * `80-marble-bluetooth.rules`: Triggers `marble-bt-addr@` to configure the onboard WCN6855 Bluetooth address from the modem.
  * `81-libssc-xiaomi-marble.rules`: Accelerometer mount matrix for SSC sensors.
  * `90-iio-sensor-proxy-ssc-accel-proximity.rules`: Enables SSC accelerometer and proximity sensors in `iio-sensor-proxy`.
  * `90-marble-internal-storage.rules`: Hides non-Linux UFS partitions (Android, firmware, persist, modem) from udisks.
* **Services & Daemons**:
  * `marble-wayland-transform` tracks the built-in screen for cameras and speakers in the graphical session.
  * `marble-speaker-rotation` routes stereo playback to the top and bottom speakers through PipeWire.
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

Requires the GLib, GStreamer app/video, systemd, Wayland client and PipeWire development headers. On Debian, the PipeWire headers are in `libpipewire-0.3-dev`.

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

The Debian package enables the user services automatically. If you previously installed the camera-only service with `make install`, run `systemctl --user disable --now marble-camera-rotation.service` before enabling the services below. Close camera apps and run `sudo systemctl try-restart marble-camera.service` after upgrading manually so running camera workers use the shared socket.

```bash
sudo systemctl enable marble-panel-on.service
sudo systemctl enable marble-hardware-tuning.service
sudo systemctl enable marble-touchboost.service
sudo systemctl enable marble-compositor-boost.service
systemctl --user enable --now marble-wayland-transform.service marble-speaker-rotation.service
```

`marble-panel-on.service` is required when booting without an initramfs; the `msm` DRM driver leaves the panel black until it goes through a disable/enable cycle before the display manager starts.

## Hardware Notes

### Screen orientation and stereo speakers

On Wayland, cameras and speakers follow the orientation shown on the built-in display. Locking screen rotation also locks their orientation.

The speaker service swaps the two channels on the existing HiFi speaker output using PipeWire's AudioConvert filter graph (`libspa-0.2-modules` on Debian). Both native PipeWire and PulseAudio applications keep using the same output. The left channel plays through the top speaker in portrait, the bottom speaker in inverted portrait and the speaker on your left in landscape. Headphones, Bluetooth, microphones and cellular calls keep their usual routing. Direct ALSA hardware playback bypasses the filter.

Stop `marble-speaker-rotation.service` to restore the hardware channel order while keeping camera rotation. Stopping `marble-wayland-transform.service` returns both clients to portrait until it starts again. Restart either unit with `systemctl --user start` followed by its name.

[The Wayland service](src/marble-wayland-transform.c) prefers the `DSI-` output and uses the sole output on single-display systems. It sends one byte (0, 1, 2 or 3 quarter turns) on connection and on each change over `$XDG_RUNTIME_DIR/marble-rotation/transform`. [The shared client](src/marble-rotation.c) checks the server's UID. The camera workers follow the active user on `seat0`. The speaker filter runs in the desktop user's own PipeWire session.

### Cameras

Each lens offers its available sizes on one V4L2 device and one PipeWire source. Choose the resolution and frame rate in your camera app if it provides those settings. Other apps choose automatically. The first format is 1080p YUYV (`1080×1920` in portrait, `1920×1080` in landscape). To check the main camera's available formats, run `v4l2-ctl -d /dev/video43 --list-formats-ext`.

The table shows portrait sizes with `marble-device-support 1.0.0-62` and `linux-xiaomi-marble 7.4.0+marble8`. In landscape, swap the width and height. For sizes with two rates, the higher rate is the default. An application can request 30 fps without changing the default for the next session.

For frame rate selection, use the matching Marble libcamera packages (Debian 0.8.0-4+marble12 or Ubuntu 0.7.0-1ubuntu2+marble10 or later). The bridge requests the frame interval when opening the camera so the sensor reads at the selected rate. Older libcamera builds may ignore the request.

| Camera | Sensor | V4L2 device | 1080p | 4K (2160×3840) | Full resolution at 30 fps |
| --- | --- | --- | --- | --- | --- |
| Marble Rear Ultrawide | Sony IMX355 | `/dev/video40` | 30/60 fps | — | 2464×3272 |
| Marble Front | Samsung S5K3P9 | `/dev/video41` | 30/60 fps | 30/45 fps | 3456×4600 |
| Marble Rear Macro | GalaxyCore GC02M1 | `/dev/video42` | 30 fps | — | 1200×1592 |
| Marble Rear Main | OmniVision OV64B40 | `/dev/video43` | 30/60 fps | 30/60 fps | 3472×4616 |

The front camera also offers **1692×3008 at 30 or 60 fps**. The 60 fps mode uses a 3072×1712 sensor crop. For 4K, choose 45 fps for smoother motion or 30 fps for the widest view. The two modes use 4096×2304 and 4608×2592 readouts respectively. Both high-rate crops use unbinned pixels without upscaling or frame duplication. The front camera does not offer 4K60. Run `v4l2-ctl -d /dev/video41 --list-formats-ext` to check your installed versions.

Earlier front camera drivers may offer only 30 fps at 4K. Drivers and device trees with only the 2304×1728 mode keep 1080p at 30 fps and 1728×2296 at full resolution. The main camera uses 4624×2608 for 4K at up to 60 fps. On older drivers it uses 4624×3472 at 30 fps.

The bridge uses GStreamer GL (`gstreamer1.0-gl`) for rotation, scaling and YUYV conversion. It preserves the source aspect ratio with letterboxing as needed. During GPU readback, the frame delivery thread uses the performance cores available to it, then restores its CPU affinity. If the pipeline fails, the bridge retries with software processing at a potentially lower frame rate. Opening a new stream retries the GPU.

The Marble loopback module reserves buffers large enough for the largest format on each camera. The bridge copies 4K and large full-resolution frames into these buffers using two threads. Older loopback modules without size negotiation offer only 1080p and use `write()`.

* On Wayland, each idle camera follows the built-in display orientation. WirePlumber republishes the camera when a turn swaps the width and height of the available formats. Apps that track camera additions and removals, including GNOME Snapshot, can switch lenses after a turn without restarting. The camera list may change order.
* Active captures rotate within their negotiated frame size. To use the new dimensions on the same lens, switch away and back or reopen the camera. Without an active Wayland session, outputs default to portrait.
* WirePlumber publishes the processed loopbacks and hides raw libcamera nodes from desktop camera pickers. Direct `cam` and `qcam` access remains available after closing apps using the loopbacks.
* The rear main camera (OV64B40) requires a kernel with the driver enabled (otherwise `/dev/video43` stays output-only). The 1080p preview uses the 4×4 binned 1920×1080 RAW10 mode.
* The rear main camera uses continuous autofocus by default with the Marble libcamera 0.8 builds for Debian and 0.7 builds for Ubuntu. This also works through V4L2 and PipeWire. Direct libcamera clients can trigger a single scan or pause continuous autofocus. The other three cameras have fixed focus.
* With `0.8.0-4+marble11` on Debian and `0.7.0-1ubuntu2+marble9` on Ubuntu, the main camera measures contrast at the centre of scaled previews and searches positions 360–720 on the GT9764 `focus_absolute` scale to cover closer subjects. The lens holds its position when the camera opens in darkness. Continuous autofocus resumes when the scene brightens. These positions are actuator settings. Manual focus in metres requires separate calibration.
* For an upright front camera, use the unflipped GRBG S5K3P9 driver (`linux-xiaomi-marble` `7.3.9+marble4` or later).
* udev starts `marble-camera.service`. The camera executable runs the supervisor and per-camera workers. Each worker releases its sensor when the last reader disconnects.
* Direct libcamera clients (such as Plasma Camera) bypass the orientation service and handle rotation themselves.
* On Debian, `linux-xiaomi-marble` ships `v4l2loopback` and `marble-device-support` pulls in the required GStreamer plugins.

Credits: LazyBonesLZY (front/macro sensor ports), dianqk ([OV64B40 patches](https://github.com/dianqk/nixos-android-devices/blob/17f4a785e2737d4635d2bf55369e519a635bde49/pkgs/linux-kernel/sm7475/marble/PATCHES.md#cameras)), and bluseliu50 / yzddmr6 for the on-demand V4L2 bridge design (see [camera/COPYING](camera/COPYING)).

### Built-in microphones

Captures stereo at 48 kHz (top mic on left, bottom mic on right in every orientation). The device tree supplies `MIC BIAS4` to `AMIC5` and assigns separate SoundWire ports to `ADC1` and `ADC4`. Plugging in a 3.5 mm headset with a microphone switches capture automatically.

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

The display orientation service, shared client, speaker rotation code and their user units are © 2026 GhfunNiHe and distributed under [MIT + No Capture 1.1](LICENSES/LicenseRef-MITNC-1.1.txt) (`LicenseRef-MITNC-1.1`). This source-available license restricts use by certain parties. Include its full text when redistributing these components, including the shared client built into the camera and speaker executables.

The camera sources retain their [MIT license](camera/COPYING). See the file headers and [Debian copyright information](debian/copyright) for the other components.
