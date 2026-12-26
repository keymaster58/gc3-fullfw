################################################################################
#
# ipcd — RTSP/ONVIF camera application for the Anyka AK3918 (GC3-FullFW).
#
# Full feature set: H.264/H.265 + MJPEG, snapshot, image controls, day/night,
# audio in + two-way audio (RTSP backchannel + web push-to-talk), motion
# detection with zones/live-level/arming, voice announcements, privacy masks,
# OSD (clock + name + outline + timezone), ONVIF (Profile S, Surveillance-
# Station friendly), web UI, auth, MQTT/Home-Assistant discovery, and web
# reboot/backup/restore/firmware-update. Fonts, sounds and web assets are
# embedded in the binary (no external files, works without an SD card).
#
# Source is vendored locally under package/ipcd/local-src so the external is
# self-contained and reproducible. It links against the Anyka SDK blobs staged
# by anyka-libs (which you populate from YOUR OWN camera dump via
# scripts/extract-vendor-blobs.sh — nothing redistributable is committed).
#
################################################################################

IPCD_VERSION = 1.7.0-gc3-fullfw
IPCD_SITE = $(BR2_EXTERNAL_ANYKA_PATH)/package/ipcd/local-src
IPCD_SITE_METHOD = local

IPCD_DEPENDENCIES = anyka-libs mbedtls

define IPCD_BUILD_CMDS
	$(TARGET_MAKE_ENV) \
		$(MAKE) -C $(@D)/src/ipcd \
		TOOLCHAIN="$(HOST_DIR)/bin" \
		LIB_DIR="$(STAGING_DIR)/usr/lib" \
		MBEDTLS_DIR="$(STAGING_DIR)/usr"
endef

define IPCD_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/src/ipcd/ipcd $(TARGET_DIR)/usr/bin/ipcd
	$(INSTALL) -D -m 0755 $(STAGING_DIR)/usr/lib/librt.so $(TARGET_DIR)/lib/librt.so
endef

$(eval $(generic-package))
