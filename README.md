# marble-device-support

Distribution-agnostic hardware support layer for the **Xiaomi Poco F5 / Redmi Note 12 Turbo** (`xiaomi-marble`, Qualcomm Snapdragon 7+ Gen 2 / SM7475).

Provides userland configuration, ALSA UCM2 audio profiles, udev rules, performance tuning services, and hardware initialization scripts for running mainline Linux distributions (postmarketOS, ALT Mobile, Void Linux, Arch Linux, Debian, etc.).

---

## Contents

* **ALSA UCM2**: Stereo speakers, WCD9385 3.5 mm headphones, and internal/headset microphone capture.
* **WirePlumber**: Automatic profile and port selection for the marble sound card.
* **udev rules**:
  * `60-marble-storage.rules`: UFS storage scheduler tuning.
  * `61-marble-gpu.rules`: Adreno 725 runtime autosuspend delay and devfreq floor.
  * `81-libssc-xiaomi-marble.rules`: accelerometer mount matrix for the SSC sensors.
  * `90-iio-sensor-proxy-ssc-accel-proximity.rules`: asks `iio-sensor-proxy` for the accelerometer and the proximity sensor (upstream only enables light and compass).
* **Services & Daemons**:
  * `marble-touchboost`: Low-overhead C daemon monitoring `/dev/input` to boost CPU frequency floor during active touch interaction, ensuring stable 120 Hz compositor response.
  * `marble-compositor-boost`: Applies `uclamp.min` (512) to wayland compositors (`phoc`, `kwin_wayland`, `gnome-shell`).
  * `marble-hardware-tuning`: Initial boot-time sysfs knobs (interconnect, GPU devfreq).
  * `marble-panel-on`: Framebuffer refresh cycling for direct boots without initramfs.
* **Drop-in configurations**:
  * `sleep.conf.d/30-marble.conf` selects suspend-to-idle (s2idle) for desktop suspend and `systemctl suspend` using the kernel's `freeze` state.
  * On Debian, ModemManager uses quick suspend/resume to keep the integrated modem visible and refresh its network state after wake.
  * `hexagonrpcd-sdsp.service.d/60-marble-registry.conf`: Redirects sensor registry path to `/usr/share/qcom`.
  * `iio-sensor-proxy.service.d/60-marble-sensors.conf`: Binds sensor proxy to SSC sensor devices.
* **System Environment**:
  * `90-xiaomi-marble.conf`: GTK4 / Wayland rendering optimizations.
  * `99-marble-vm.conf`: Virtual memory dirty page thresholds for zram.

---

## Building and Installation

### Build

Building the camera service requires the GStreamer development files for
`gstreamer-app-1.0` and `gstreamer-video-1.0`.

```bash
make
```

### Installation

```bash
sudo make install PREFIX=/usr
```

For an existing desktop session, run `systemctl --user restart wireplumber`
after installation to load the audio policy.

### Side fingerprint sensor

On a marble with the **FPC 1540** sensor, the diagnostic can ask the stock
`fpcmar` trusted application to wait for a finger. It requires the FPC kernel
driver, Qualcomm QTEE at `/dev/tee0`, and the stock firmware on `modem_a`.
It mounts that partition read-only for the duration of the test. For a native
build, install libminkadaptor 1.2.9 with its pkg-config file and Linux UAPI
headers that define `TEE_IMPL_ID_QTEE`.

```sh
make marble-fpc-sensor
sudo make install-fingerprint
sudo marble-fpc-test
```

When `TOUCH_READY` appears, rest a fingertip on the side key for a second
and lift it. The test waits up to four minutes. `TOUCH_CONFIRMED` requires a
new interrupt and a positive finger-presence result from the trusted
application. To test enrollment challenge rotation without touching the
sensor, run `sudo marble-fpc-test --check-enrollment-challenge`.
`CHALLENGE_CONFIRMED` requires two distinct, nonzero responses in the same
session. Fingerprint enrollment, matching and desktop unlock are still
unavailable. Goodix 3626 hardware needs a different user-space client.

The libfprint driver can claim the FPC sensor by starting
`/usr/libexec/marble-fpc-sensor --session /run/marble/fingerprint/firmware/image`
with two pipes. The firmware directory must already be mounted read-only.
The process returns `READY` after it has acquired the device lock, initialized
the signed application and sensor, and read the FPC hardware ID. It holds the
lock for the lifetime of the claim. Commands and replies are newline-delimited.

| Command | Reply |
| --- | --- |
| `WAIT` | `ARMED` when the sensor is waiting, then `TOUCH` after it confirms finger presence. |
| `WATCH` | `ARMED` once, then `PRESENT` and `ABSENT` as the trusted application confirms contact and lift-off. |
| `CANCEL` | An active wait completes with `ERROR 125` (ECANCELED). The claim stays open. |
| `CLOSE` | `OK` after the sensor powers down and the claim is released. Closing the input pipe also releases the claim. |

An error reply contains `ERROR` and a positive Linux error number. Diagnostic
messages go to standard error. The process reads the chip model from the
trusted application's response and clears the factory information buffer.
The marble FPC sensor tested here reports model byte `0x18`. The reader can
be claimed only when that model responds.

Use Debian's `fprintd` for the D-Bus service. On a new installation the
marble libfprint driver also needs the sensor helper shown above, access to
`/dev/tee0` from the service, and the read-only firmware mount. Check the
installed service version with `apt-cache policy fprintd libpam-fprintd`
before comparing results. Debian forky's arm64 `1.94.5-4+b2` could still
list the reader after suspend while claiming it failed with a broken pipe.
A local test build fixed the broken pipe by initializing
`sleep_inhibit_fd` to `-1` in `fprint_manager_init()`. To check a newer
Debian build, claim and release the reader after resume.

Enrollment work starts at the stock Gatekeeper 1.0 service. On the tested
mainline kernel, the Android hardware service manager did not answer on
`/dev/hwbinder`, and the stock listener daemon needed `/dev/qseecom`.
The next milestone is for Gatekeeper to authorize a fresh sensor challenge
after the user confirms their credential. Once the driver can enroll and
match prints, test through KDE, list the new print with
`fprintd-list "$USER"`, and check both a match and a non-match with
`fprintd-verify "$USER"`.

LazyBonesLZY ported the marble fingerprint kernel drivers. Fingerprint Cards
AB credits Aleksej Makarov and Henrik Tillman for the FPC driver. The client
uses ianchb's QSEECom object interface header and Qualcomm's MINK adaptor.
[Kernel port](https://github.com/LazyBonesLZY/linux-marble/commit/07d993a17b11f0da3d8d942f228e6ddc20341867) ·
[ianchb's interface header](https://github.com/ianchb/xiaomi-sheng-fingerprint/blob/76e7301163b0e708f609c9864b3e5833e9f57402/backend/include/fpc_qtee_compat.h) ·
[Qualcomm MINK adaptor](https://github.com/qualcomm/minkipc/tree/ce145804d9e994e0a7913f8d224d52e84bce6608/libminkadaptor)

### Cameras

Select a camera by name in a V4L2 or PipeWire application. The bridge outputs
480×640 YUYV video for a phone held upright.

| Camera | Sensor | V4L2 device |
| --- | --- | --- |
| Marble Rear Ultrawide | Sony IMX355 | `/dev/video40` |
| Marble Front | Samsung S5K3P9 | `/dev/video41` |
| Marble Rear Macro | GalaxyCore GC02M1 | `/dev/video42` |
| Marble Rear Main | OmniVision OV64B40 | `/dev/video43` |

The main camera requires a kernel that registers the OV64B40 sensor. On older
kernels its reserved node stays output-only and desktop applications see the
other three cameras. To align the portrait views, the bridge rotates the main
sensor's image 90° clockwise and the other three sensors' images 90°
counterclockwise.

On Debian, `linux-xiaomi-marble` includes the v4l2loopback module and
`marble-device-support` depends on the required GStreamer plugins.
The services start automatically when udev
discovers the cameras and release each sensor when capture ends. For direct
libcamera access, close the application using the lens and run `qcam` or `cam`.

LazyBonesLZY ported the front and macro sensors, and dianqk contributed the
OV64B40 driver and its board wiring. The V4L2 bridge adapts bluseliu50's
on-demand camera design from yzddmr6's Xiaomi Pad 8 Pro project.
[OV64B40 kernel patches](https://github.com/dianqk/nixos-android-devices/blob/17f4a785e2737d4635d2bf55369e519a635bde49/pkgs/linux-kernel/sm7475/marble/PATCHES.md#cameras)
and [V4L2 bridge source credits and license](camera/COPYING).

### Built-in microphones

Desktop recording captures the top microphone on the left channel and the
bottom microphone on the right at 48 kHz, matching the speakers. The marble
device tree supplies MIC BIAS4 to AMIC5 and assigns separate SoundWire ports
to ADC1 and ADC4.
Plugging in a 3.5 mm headset with a microphone selects the headset input.

### Cellular calls

On Debian, install `plasma-dialer` for calls and `spacebar` for SMS. Handset
calls use the front earpiece. Speakerphone uses the top-edge and bottom
loudspeakers. Both routes use the built-in primary microphone.
It requires the marble hostless voice driver and an LPASS TX driver that
tracks DEC1 and DEC3 independently. If the first call works but the next
is silent and the kernel logs `voice backend TX requires two channels`,
update the TX driver.

Connect the phone to the Internet once before making the first call.
NetworkManager downloads the AudioReach profile for `ADSP.HT.5.7-01183-WAIPIO-1`,
checks its SHA-256 and installs it in `/lib/firmware/qcom/marble-voice-active.bin`.
The next call loads it immediately. If you upgraded while already online,
or want to retry a failed download, run
`sudo /usr/lib/NetworkManager/dispatcher.d/90-marble-voice-profile`.
The profile includes the stock Android DSP calibration. Its upstream builder
reproduces it from the published graph and calibration data.
[Marble call audio profile and firmware compatibility](https://github.com/Halhadus/marble-call-audio/tree/8016413cda4f8acf340754ce3d09251fa37e12da)

For the speakerphone button, install the Marble build of `callaudiod`
(`0.1.99-1+marble3`). It switches between the two call profiles exposed by
WirePlumber. The AW88263S driver must also restore the amplifier's playback
configuration on wake so the bottom loudspeaker stays silent in handset mode.
After restarting the desktop audio session, `alsaucm -c hw:0 list _verbs`
should list `HiFi` and `Voice Call`. During a call,
`amixer -c 0 cget name='Voice Call Switch'` should report `on` and return
to `off` after hangup. With speakerphone off, listen at the front earpiece.
With it on, listen at the loudspeaker openings. Ask the other party to
confirm they hear the primary microphone.

### Wired audio requirements

The UCM profile requires a matching kernel device tree and AudioReach topology:

* `WCD Playback` DAI link on `RX_CODEC_DMA_RX_0`, plus the WCD headphone DAPM routes.
* An RX0 playback graph in `SM8475-Xiaomi-Marble-tplg.bin`, alongside the existing
  TDM speaker and TX3 capture graphs.
* An MBHC headset threshold matched to MICBIAS2. The tested 2.75 V bias uses a
  2.6 V headset threshold; retaining the 1.7 V reference threshold misclassifies
  the tested microphone headset as line-out.

Install these dependencies together with this profile. The earlier
speaker-only topology lacks controls used by the new UCM verb.

`Headphones` and `Headset` use ALSA jack controls to switch output and input
when plugged in, with `Speaker` and `Mic` as the unplugged paths. Playback uses
PCM 1 for headphones and PCM 0 for speakers; capture uses PCM 2. Capture needs
two PCM channels even though the tested headset microphone supplies a mono
signal on channel 0. The verified headphone path is S16_LE, 48 kHz, stereo.
Codec capabilities alone do not establish 24-bit / 192 kHz support end to end.

Validated on the existing `7.2.8-sm8475-ged12055` kernel with the matching DTB
and topology: stereo headphone listening, external microphone quiet/tap/speech
recording, physical jack switching, and single-button `KEY_MEDIA` input events.
Speaker output after unplugging was also confirmed by listening. On kernels
with a linked speaker volume, the desktop slider controls both amplifiers up
to the kernel's Music gain limit. Older kernels use fixed speaker gains and
software volume. Headphones retain their own gain setting.

### Optional 24-bit / 192 kHz headphones

With WirePlumber 0.5, install the headphone-only rule using
`sudo make WITH_HEADSET_HIRES=1 PREFIX=/usr install` (or `install-debian`).
This option defaults to off. First install the matching kernel and topology:

* Marble RX0 must preserve the negotiated format/rate instead of forcing S16/48,
  and its private CodecDMA DAI must advertise 192 kHz.
* AudioReach PCM and shared-memory messages must describe ALSA `S24_LE` as
  24 valid bits in a 32-bit container, LSB-aligned with Q23. Packed 24-bit
  messages do not match this ALSA format.
* The MM2 playback topology must permit S24_LE at 192 kHz; leave speaker and
  capture graphs unchanged.

Validated with kernel `7.2.8-sm8475-gad041bd-headset-hires` (headset2 module
payload), PipeWire 1.6.9 and WirePlumber 0.5.18: native S24/48 and S24/192 stereo
listening, actual desktop ALSA S24_LE/192000 playback, and simultaneous S16/48000
headset capture. This describes the digital transport; analogue effective
resolution has not been measured. Speakers and microphones retain their own
formats. Lower-rate content is resampled for the headphone output.

After installing, restart the user's WirePlumber service with
`systemctl --user restart wireplumber`. Remove
`/usr/share/wireplumber/wireplumber.conf.d/99-marble-headset-hires.conf` and restart
WirePlumber before reverting to a kernel/topology without these capabilities.
Installing with the option disabled does not remove a previously installed rule.

### Additional Debian/Ubuntu integration

This fork also owns the runtime support previously kept in Debian packaging:

* `src/marble-imsctl.c`: QMI IMS enablement and status/check commands.
* `scripts/marble-helper` restores factory radio addresses, waits for the SIM,
  recovers the modem, and starts IMS. Its service units live in `systemd/`.
* `modprobe/`, `network-manager/`, and `camera/`: WLAN load ordering, an opt-in
  China Telecom APN, and the IMX355 black-level configuration.
* `systemd/debian/`: hexagonrpcd wrapper and sensor restart drop-ins.

The base build defaults to `WITH_IMS=0`. For the full Debian integration use
libqmi >= 1.39.1, libqrtr-glib, GLib/GIO development packages and pkg-config:

```sh
make WITH_IMS=1
sudo make WITH_IMS=1 PREFIX=/usr install-debian
```

`DESTDIR` is supported for staging. `install-debian` includes the base install,
selects `hexagonrpcd.service`, installs the modem recovery timer, and masks the
competing `bootmac-bluetooth.service`. It does not start any services.
On Debian, the sensor daemon starts when the SDSP FastRPC node is available.
It serves the compiled sensor registry from firmware-xiaomi-marble. The raw
JSON inputs are hidden from the daemon so the DSP can use that registry directly.

If you installed `marble-sensors-watch.service` with `make install-debian`,
run these commands once before updating your manual installation.

```sh
sudo systemctl disable --now marble-sensors-watch.service
sudo rm -f /usr/lib/systemd/system/marble-sensors-watch.service
sudo systemctl daemon-reload
```

The Debian package handles this cleanup during upgrades.

Its WLAN blacklist requires `marble-mac-restore.service` to be enabled and a
kernel that reads the persist-derived `wlan_mac.bin`; keep these together.
When the onboard Bluetooth controller appears, udev starts
`marble-bt-addr@hciN.service` for that controller. It reads the Bluetooth
address from the modem with `qmicli`, reverses the six bytes into BlueZ display
order, and verifies the public address after setting it. If the modem is still
starting, only the Bluetooth service retries. Upgrades from the WLAN-derived
address take effect the next time the controller registers, normally at reboot.
Previously paired devices may need to be paired again.
`ct-data` stays disconnected until explicitly activated and is installed with
mode 0600. Camera tuning currently supplies black level only.

After installation on a compatible Debian system, enable the additional units:

```sh
sudo systemctl daemon-reload
sudo systemctl enable marble-mac-restore.service
sudo systemctl enable marble-modem-recover.timer marble-ims-enable.service
```

IMS additionally requires the modem/QRTR stack and 81voltd; omit the IMS unit
when building with `WITH_IMS=0`. The kernel exposes QRTR in the initial network
namespace, so the Debian integration runs 81voltd in that namespace.
The desktop can start while the modem registers. With a locked SIM, the
modem can accept the IMS settings and report that registration is pending.
Use `sudo /usr/libexec/marble-imsctl status` to see the current registration.
Debian packages still own dependencies,
maintainer hooks and `dh_fixperms` handling. On other distributions adapt
service names and package file manifests before selecting this integration.
The base `install` does not install the Debian recovery/configuration set.

### Enabling Services (systemd)

```bash
sudo systemctl enable marble-panel-on.service
sudo systemctl enable marble-hardware-tuning.service
sudo systemctl enable marble-touchboost.service
sudo systemctl enable marble-compositor-boost.service
```

`marble-panel-on.service` is required on any system that boots without an
initramfs: the msm DRM driver lights the panel only after a disable/enable
cycle, so without it the screen stays black even though the system is up.
It has to run before the display manager, which the unit orders itself.

---

## License

GPL-2.0-or-later / MIT (see individual file headers).
