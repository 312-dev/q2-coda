################################################################################
#
# q2tuner: tuner/ from the commit tools/vampos.py exported into $(VAMP_SRC)/vamp
#
################################################################################

Q2TUNER_VERSION = $(shell cat $(VAMP_SRC)/vamp/COMMIT 2>/dev/null)
Q2TUNER_SITE = $(VAMP_SRC)/vamp
Q2TUNER_SITE_METHOD = local
Q2TUNER_LICENSE = GPL-3.0+
Q2TUNER_LICENSE_FILES = LICENSE
Q2TUNER_DEPENDENCIES = libcurl

define Q2TUNER_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D)/tuner OUT=$(@D)/out CC="$(TARGET_CC)" CFLAGS="$(TARGET_CFLAGS)" \
		LDFLAGS="$(TARGET_LDFLAGS)" $(@D)/out/q2tuner $(@D)/out/q2radiofetch
endef

# q2radiofetch's defaults (patch/radiofetch.c): its tables in /usr/share/q2radio, the CA file q2scrobd installs
define Q2TUNER_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/out/q2tuner $(TARGET_DIR)/usr/bin/q2tuner
	$(INSTALL) -D -m 0755 $(@D)/out/q2radiofetch $(TARGET_DIR)/usr/bin/q2radiofetch
	$(INSTALL) -D -m 0644 $(@D)/assets/radio/stations.bin $(TARGET_DIR)/usr/share/q2radio/stations.bin
	$(INSTALL) -D -m 0644 $(@D)/assets/radio/zcta.bin $(TARGET_DIR)/usr/share/q2radio/zcta.bin
endef

$(eval $(generic-package))
