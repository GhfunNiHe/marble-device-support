PREFIX ?= /usr
DESTDIR ?=

CC ?= gcc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -Wall -Wextra
LDFLAGS ?=
# IMS needs newer libqmi APIs; the base support layer builds without them.
WITH_IMS ?= 0
# Enable only with the matching high-rate kernel and AudioReach topology.
WITH_HEADSET_HIRES ?= 0
# The FPC diagnostic needs Qualcomm's libminkadaptor and QTEE kernel headers.
WITH_FINGERPRINT ?= 0
MINK_CFLAGS = $(shell $(PKG_CONFIG) --cflags minkadaptor)
MINK_LIBS = $(shell $(PKG_CONFIG) --libs minkadaptor)
FPC_SRC = fingerprint/fpcmar-sensor.c fingerprint/marble_touch.c fingerprint/marble_firmware.c
IMS_PACKAGES = qmi-glib qrtr-glib gio-2.0 glib-2.0

BIN = marble-touchboost marble-camera marble-wayland-transform marble-speaker-rotation
ROTATION_SRC = src/marble-rotation.c src/marble-rotation.h
ROTATION_PACKAGES = glib-2.0 libsystemd
ifeq ($(WITH_IMS),1)
BIN += marble-imsctl
endif

.PHONY: all clean install

all: $(BIN)

marble-fpc-sensor: $(FPC_SRC) fingerprint/fpc_qtee_compat.h fingerprint/marble_sensor.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -D_GNU_SOURCE $(MINK_CFLAGS) $(FPC_SRC) $(LDFLAGS) $(MINK_LIBS) -o $@

.PHONY: install-fingerprint
install-fingerprint: marble-fpc-sensor
	install -D -m 755 marble-fpc-sensor $(DESTDIR)$(PREFIX)/libexec/marble-fpc-sensor
	install -D -m 755 fingerprint/marble-fpc-test $(DESTDIR)$(PREFIX)/sbin/marble-fpc-test
	install -d $(DESTDIR)$(PREFIX)/share/doc/marble-fpc-test
	install -m 644 fingerprint/COPYING fingerprint/LICENSE fingerprint/NOTICE $(DESTDIR)$(PREFIX)/share/doc/marble-fpc-test/

ifeq ($(WITH_FINGERPRINT),1)
all: marble-fpc-sensor
install: install-fingerprint
endif

marble-touchboost: src/marble-touchboost.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $<

marble-camera: PACKAGES = gstreamer-app-1.0 gstreamer-video-1.0 $(ROTATION_PACKAGES)
marble-camera: camera/marble-camera.c camera/marble-camera-multicall.c camera/marble-camera.h $(ROTATION_SRC)
marble-wayland-transform: PACKAGES = wayland-client libsystemd
marble-wayland-transform: src/marble-wayland-transform.c src/marble-rotation.h
marble-speaker-rotation: PACKAGES = libpipewire-0.3 $(ROTATION_PACKAGES)
marble-speaker-rotation: audio/marble-speaker-rotation.c $(ROTATION_SRC)

marble-camera marble-wayland-transform marble-speaker-rotation:
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc $$($(PKG_CONFIG) --cflags $(PACKAGES)) \
		$(LDFLAGS) -o $@ $(filter %.c,$^) $$($(PKG_CONFIG) --libs $(PACKAGES))

marble-imsctl: src/marble-imsctl.c
	$(PKG_CONFIG) --atleast-version=1.39.1 qmi-glib
	$(PKG_CONFIG) --exists $(IMS_PACKAGES)
	$(CC) $(CPPFLAGS) -DQMI_DISABLE_DEPRECATED $(CFLAGS) $$($(PKG_CONFIG) --cflags $(IMS_PACKAGES)) \
		$(LDFLAGS) -o $@ $< $$($(PKG_CONFIG) --libs $(IMS_PACKAGES))

clean:
	rm -f marble-touchboost marble-imsctl marble-camera marble-camera-manager marble-wayland-transform marble-speaker-rotation marble-fpc-sensor

install: all
	# Binary and helper scripts
	install -d $(DESTDIR)$(PREFIX)/libexec
	install -m 755 $(BIN) $(DESTDIR)$(PREFIX)/libexec/
	ln -sfn marble-camera $(DESTDIR)$(PREFIX)/libexec/marble-camera-manager
	install -m 755 scripts/marble-hardware-tuning.sh $(DESTDIR)$(PREFIX)/libexec/marble-hardware-tuning.sh
	install -m 755 scripts/marble-panel-on.sh $(DESTDIR)$(PREFIX)/libexec/marble-panel-on
	install -m 755 scripts/marble-compositor-boost.sh $(DESTDIR)$(PREFIX)/libexec/marble-compositor-boost
	install -m 755 scripts/marble-helper $(DESTDIR)$(PREFIX)/libexec/marble-helper

	install -D -m 644 LICENSES/LicenseRef-MITNC-1.1.txt $(DESTDIR)$(PREFIX)/share/doc/marble-device-support/LicenseRef-MITNC-1.1.txt

	# Camera module options and desktop integration
	install -D -m 644 camera/modprobe/v4l2loopback.conf $(DESTDIR)$(PREFIX)/lib/modprobe.d/marble-camera.conf
	install -D -m 644 camera/wireplumber/50-marble-camera.conf $(DESTDIR)$(PREFIX)/share/wireplumber/wireplumber.conf.d/50-marble-camera.conf
	install -D -m 644 camera/wireplumber/marble-camera.lua $(DESTDIR)$(PREFIX)/share/wireplumber/scripts/marble-camera.lua
	install -D -m 644 camera/COPYING $(DESTDIR)$(PREFIX)/share/doc/marble-device-support/camera-COPYING

	# Load the WCD9385 codec and QRTR transport before audio/ModemManager start.
	install -D -m 644 modules-load/modules-load.conf $(DESTDIR)$(PREFIX)/lib/modules-load.d/modules-load.conf

	# ALSA UCM2 profiles
	install -d $(DESTDIR)$(PREFIX)/share/alsa/ucm2/conf.d/sm8450
	install -m 644 alsa/ucm2/conf.d/sm8450/SM8475-Xiaomi-Marble.conf $(DESTDIR)$(PREFIX)/share/alsa/ucm2/conf.d/sm8450/
	install -d $(DESTDIR)$(PREFIX)/share/alsa/ucm2/Qualcomm/sm8450/xiaomi-marble
	install -m 644 alsa/ucm2/Qualcomm/sm8450/xiaomi-marble/*.conf $(DESTDIR)$(PREFIX)/share/alsa/ucm2/Qualcomm/sm8450/xiaomi-marble/
	# WirePlumber audio policy
	install -D -m 644 wireplumber/51-marble-audio.conf $(DESTDIR)$(PREFIX)/share/wireplumber/wireplumber.conf.d/51-marble-audio.conf
	# NetworkManager runs symlinks into no-wait.d without delaying other events.
	install -D -m 755 network-manager/90-marble-voice-profile $(DESTDIR)$(PREFIX)/lib/NetworkManager/dispatcher.d/no-wait.d/90-marble-voice-profile
	ln -sfn no-wait.d/90-marble-voice-profile $(DESTDIR)$(PREFIX)/lib/NetworkManager/dispatcher.d/90-marble-voice-profile
ifeq ($(WITH_HEADSET_HIRES),1)
	install -d $(DESTDIR)$(PREFIX)/share/wireplumber/wireplumber.conf.d
	install -m 644 wireplumber/99-marble-headset-hires.conf $(DESTDIR)$(PREFIX)/share/wireplumber/wireplumber.conf.d/
endif

	# udev rules
	install -d $(DESTDIR)$(PREFIX)/lib/udev/rules.d
	install -m 644 udev/60-marble-storage.rules $(DESTDIR)$(PREFIX)/lib/udev/rules.d/
	install -m 644 udev/61-marble-gpu.rules $(DESTDIR)$(PREFIX)/lib/udev/rules.d/
	install -m 644 camera/udev/72-marble-camera.rules $(DESTDIR)$(PREFIX)/lib/udev/rules.d/
	install -m 644 udev/81-libssc-xiaomi-marble.rules $(DESTDIR)$(PREFIX)/lib/udev/rules.d/
	install -m 644 udev/90-iio-sensor-proxy-ssc-accel-proximity.rules $(DESTDIR)$(PREFIX)/lib/udev/rules.d/
	install -m 644 udev/90-marble-internal-storage.rules $(DESTDIR)$(PREFIX)/lib/udev/rules.d/

	# systemd units
	install -d $(DESTDIR)$(PREFIX)/lib/systemd/system
	install -m 644 camera/systemd/marble-camera.service $(DESTDIR)$(PREFIX)/lib/systemd/system/
	install -m 644 systemd/marble-hardware-tuning.service $(DESTDIR)$(PREFIX)/lib/systemd/system/
	install -m 644 systemd/marble-touchboost.service $(DESTDIR)$(PREFIX)/lib/systemd/system/
	install -m 644 systemd/marble-panel-on.service $(DESTDIR)$(PREFIX)/lib/systemd/system/
	install -m 644 systemd/marble-compositor-boost.service $(DESTDIR)$(PREFIX)/lib/systemd/system/
ifeq ($(WITH_IMS),1)
	install -m 644 systemd/marble-ims-enable.service $(DESTDIR)$(PREFIX)/lib/systemd/system/
endif

	install -d $(DESTDIR)$(PREFIX)/lib/systemd/user
	install -m 644 systemd/marble-wayland-transform.service systemd/marble-speaker-rotation.service $(DESTDIR)$(PREFIX)/lib/systemd/user/

	# systemd drop-ins
	install -D -m 644 systemd/sleep.conf.d/30-marble.conf $(DESTDIR)$(PREFIX)/lib/systemd/sleep.conf.d/30-marble.conf
	install -d $(DESTDIR)$(PREFIX)/lib/systemd/system/hexagonrpcd-sdsp.service.d
	install -m 644 systemd/drop-ins/hexagonrpcd-sdsp.service.d/60-marble-registry.conf $(DESTDIR)$(PREFIX)/lib/systemd/system/hexagonrpcd-sdsp.service.d/
	install -d $(DESTDIR)$(PREFIX)/lib/systemd/system/iio-sensor-proxy.service.d
	install -m 644 systemd/drop-ins/iio-sensor-proxy.service.d/60-marble-sensors.conf $(DESTDIR)$(PREFIX)/lib/systemd/system/iio-sensor-proxy.service.d/

	# sysctl and environment
	install -d $(DESTDIR)$(PREFIX)/lib/sysctl.d
	install -m 644 sysctl/99-marble-vm.conf $(DESTDIR)$(PREFIX)/lib/sysctl.d/
	install -d $(DESTDIR)$(PREFIX)/lib/environment.d
	install -m 644 environment/90-xiaomi-marble.conf $(DESTDIR)$(PREFIX)/lib/environment.d/

	# Debian runs a wrapper unit rather than the per-DSP hexagonrpcd unit.
	install -m 644 systemd/marble-mac-restore.service $(DESTDIR)$(PREFIX)/lib/systemd/system/
	install -m 644 systemd/marble-bt-addr@.service $(DESTDIR)$(PREFIX)/lib/systemd/system/
	install -m 644 udev/80-marble-bluetooth.rules $(DESTDIR)$(PREFIX)/lib/udev/rules.d/
ifeq ($(WITH_IMS),1)
	install -D -m 644 systemd/debian/81voltd.service.d/60-marble-qrtr.conf $(DESTDIR)$(PREFIX)/lib/systemd/system/81voltd.service.d/60-marble-qrtr.conf
endif
	install -D -m 644 systemd/debian/ModemManager.service.d/60-marble-suspend.conf $(DESTDIR)$(PREFIX)/lib/systemd/system/ModemManager.service.d/60-marble-suspend.conf
	# NetworkManager requires keyfiles to be private, even with no credentials.
	install -d $(DESTDIR)$(PREFIX)/lib/modprobe.d
	install -m 644 modprobe/marble-wlan.conf $(DESTDIR)$(PREFIX)/lib/modprobe.d/
	install -d $(DESTDIR)$(PREFIX)/lib/NetworkManager/system-connections
	install -m 600 network-manager/ct-data.nmconnection $(DESTDIR)$(PREFIX)/lib/NetworkManager/system-connections/
	install -d $(DESTDIR)$(PREFIX)/lib/systemd/system/hexagonrpcd.service.d
	install -m 644 systemd/debian/hexagonrpcd.service.d/60-marble.conf $(DESTDIR)$(PREFIX)/lib/systemd/system/hexagonrpcd.service.d/
	rm -rf $(DESTDIR)$(PREFIX)/lib/systemd/system/hexagonrpcd-sdsp.service.d
	sed -i \
		-e 's|^Wants=hexagonrpcd-sdsp\.service$$|Wants=hexagonrpcd.service|' \
		-e 's|^After=hexagonrpcd-sdsp\.service$$|After=hexagonrpcd.service|' \
		$(DESTDIR)$(PREFIX)/lib/systemd/system/iio-sensor-proxy.service.d/60-marble-sensors.conf
	install -m 644 systemd/debian/iio-sensor-proxy.service.d/70-marble-restart.conf $(DESTDIR)$(PREFIX)/lib/systemd/system/iio-sensor-proxy.service.d/
	# Only the modem supplies the onboard controller's public address.
	install -d $(DESTDIR)/etc/systemd/system
	ln -sfn /dev/null $(DESTDIR)/etc/systemd/system/bootmac-bluetooth.service
