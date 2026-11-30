################################################################################
#
# cvi-pinmux — vendor pad multiplexing tool ("pinmux") for Sophgo SoCs
#
################################################################################

# The upstream tree carries no license text; the hash pins what is built.
CVI_PINMUX_VERSION = 1.0.0
CVI_PINMUX_SITE = $(call github,milkv-duo,cvi-pinmux,$(CVI_PINMUX_VERSION))
CVI_PINMUX_LICENSE = Proprietary

ifeq ($(BR2_PACKAGE_CVI_PINMUX_CV180X),y)
CVI_PINMUX_CHIP = cv180x
else
CVI_PINMUX_CHIP = sg200x
endif

define CVI_PINMUX_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) \
		$(wildcard $(@D)/$(CVI_PINMUX_CHIP)/*.c) -o $(@D)/pinmux
endef

define CVI_PINMUX_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/pinmux $(TARGET_DIR)/usr/bin/pinmux
endef

$(eval $(generic-package))
