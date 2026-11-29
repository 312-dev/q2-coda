################################################################################
#
# vamp-assets: assets/ from the commit tools/vampos.py exported into $(VAMP_SRC)/vamp
#
################################################################################

VAMP_ASSETS_VERSION = $(shell cat $(VAMP_SRC)/vamp/COMMIT)
VAMP_ASSETS_SITE = $(VAMP_SRC)/vamp
VAMP_ASSETS_SITE_METHOD = local
VAMP_ASSETS_LICENSE = OFL-1.1, Apache-2.0 (Special Elite), GPL-3.0+ (the games' art)
VAMP_ASSETS_LICENSE_FILES = assets/fonts/Inter-OFL.txt LICENSE assets/fonts/Baloo2-OFL.txt assets/fonts/Bungee-OFL.txt assets/fonts/LibreBaskerville-OFL.txt assets/fonts/PatrickHand-OFL.txt assets/fonts/PlayfairDisplay-OFL.txt assets/fonts/Righteous-OFL.txt assets/fonts/SpecialElite-LICENSE.txt

# The engine games' art and their rows' icons (docs/games-engine.md), at the paths patch/game_*.c and patch/peq.h
# GAMES_ICONS open, with the licence of each font an art file is drawn from beside it (test/unit/test_font_notices.py):
# tools/build.py GAMES_ART's files, each from its path under assets/, installed where today's Vamp's
# root filesystem has them (GAMES_DATA). test/unit/test_vampos_games.py holds this list to GAMES_ART.
VAMP_ASSETS_GAMES = /usr/share/q2games
define VAMP_ASSETS_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/Inter-Regular.ttf $(TARGET_DIR)/usr/share/vamp/fonts/inter.ttf
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/Inter-Medium.ttf $(TARGET_DIR)/usr/share/vamp/fonts/inter-medium.ttf
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/Inter-OFL.txt $(TARGET_DIR)/usr/share/vamp/fonts/Inter-OFL.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/games/solitaire.bin $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/solitaire.bin
	$(INSTALL) -D -m 0644 $(@D)/assets/popstall/art.bin $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/popstall/art.bin
	$(INSTALL) -D -m 0644 $(@D)/assets/games/callerten.bin $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/callerten.bin
	$(INSTALL) -D -m 0644 $(@D)/assets/games/embergarden.bin $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/embergarden.bin
	$(INSTALL) -D -m 0644 $(@D)/assets/games/icons/popstall.png $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/icons/popstall.png
	$(INSTALL) -D -m 0644 $(@D)/assets/games/icons/solitaire.png $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/icons/solitaire.png
	$(INSTALL) -D -m 0644 $(@D)/assets/games/icons/sudoku.png $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/icons/sudoku.png
	$(INSTALL) -D -m 0644 $(@D)/assets/games/icons/callerten.png $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/icons/callerten.png
	$(INSTALL) -D -m 0644 $(@D)/assets/games/icons/embergarden.png $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/icons/embergarden.png
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/Bungee-OFL.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/popstall/Bungee-OFL.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/Bungee-OFL.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/Bungee-OFL.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/Righteous-OFL.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/Righteous-OFL.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/LibreBaskerville-OFL.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/LibreBaskerville-OFL.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/PlayfairDisplay-OFL.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/PlayfairDisplay-OFL.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/Baloo2-OFL.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/Baloo2-OFL.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/PatrickHand-OFL.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/PatrickHand-OFL.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/SpecialElite-LICENSE.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/SpecialElite-LICENSE.txt
	$(INSTALL) -D -m 0644 $(@D)/assets/fonts/LibreBaskerville-OFL.txt $(TARGET_DIR)$(VAMP_ASSETS_GAMES)/icons/LibreBaskerville-OFL.txt
endef

$(eval $(generic-package))
