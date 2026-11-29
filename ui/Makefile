# Built by tools/ui.py, which passes the compiler, stb_truetype's folder, SQLite's header and library:
#   make OUT=build/host CC=cc STB=DIR STBI=DIR SQLITE_INC=DIR SQLITE_LIB=/usr/lib/<arch>-linux-gnu/libsqlite3.so.0
#   make OUT=build/mips CC="mips-mti-linux-gnu-gcc -EL ..." STB=DIR STBI=DIR SQLITE_INC=DIR SQLITE_LIB=ROOTFS/usr/lib/libsqlite3.so.0.8.6
OUT ?= build/host
STRIP ?= strip
SRC := main.c ui.c anim.c fb.c panel.c draw.c text.c image.c input.c theme.c status.c lib.c api.c player.c now.c notice.c art.c config.c list.c card.c page_songs.c page_library.c page_settings.c page_display.c page_playback.c page_controls.c page_mostplayed.c page_general.c page_wifi.c page_bluetooth.c page_radio.c radio_pane.c page_control.c page_home.c page_now.c page_lyrics.c lyrics.c page_depth.c page_gallery.c page_edit.c page_menu.c guest.c cells.c pages.c qr.c guest_set.c entry.c kb.c page_keyboard.c kb_strip.c kb_ring.c kb_groups.c kb_qwerty.c kb_decode.c kb_prior.c sidekeys.c lockcard.c page_search.c page_coverflow.c libask.c q2lists.c page_about.c page_folder.c page_years.c page_battery.c page_ratings.c awake.c page_datetime.c page_reset.c page_network.c page_eq.c page_upnext.c page_stream.c page_usb.c page_carremote.c page_sleep.c eq_curve.c q2spot.c wait.c page_app.c page_app_local.c page_storage.c game_host.c page_games.c page_ring.c game_rawtest.c \
       ../patch/wheel_accel.c ../patch/peq.c ../patch/hash.c ../patch/game_sudoku.c
OBJ := $(patsubst %.c,$(OUT)/%.o,$(notdir $(SRC)))
# GCC 14 (Buildroot's, VampOS's image) makes these four errors; every compiler that builds q2ui is held to them so
# a missing header or a value returned from a void function fails here first, not in VampOS's image build. GCC 14
# files the last under -Wreturn-mismatch, which GCC 13 (the host's) and 9.3 (the --dev MIPS toolchain's) do not know;
# they file it under -Wreturn-type, which GCC 14 still takes, so -Werror=return-type is the one every compiler here
# understands
STRICT := -Werror=implicit-function-declaration -Werror=implicit-int -Werror=incompatible-pointer-types \
          -Werror=return-type
CFLAGS := -std=c11 -D_GNU_SOURCE -O2 -g -Wall -Wextra $(STRICT) -ffunction-sections -fdata-sections -isystem $(STB) -isystem $(STBI) -isystem $(SQLITE_INC)
# SQLite linked by file: the root filesystem has the library and no header, and no libsqlite3.so link for -l
LIBS := $(SQLITE_LIB) -Wl,--allow-shlib-undefined -lm -lpthread

$(OUT)/q2ui: $(OBJ)
	$(CC) -o $@.debug $(OBJ) -Wl,--gc-sections $(LIBS)
	$(STRIP) -o $@ $@.debug

# the toolkit's own checks (test_engine.c): everything but main.c, with stdarg for its printer
$(OUT)/q2ui-test: $(filter-out $(OUT)/main.o,$(OBJ)) $(OUT)/test_engine.o
	$(CC) -o $@ $^ -Wl,--gc-sections $(LIBS) -ldl

# the card apps' client and its hostile-input checks (test_q2spot.c), alone, under the address and undefined-behaviour
# sanitizers: a reply past a bound stops the run
SANITIZE := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
$(OUT)/q2spot-test: test_q2spot.c q2spot.c q2ui.h cells.h ../patch/tokens.h | $(OUT)
	$(CC) $(filter-out -O2,$(CFLAGS)) -O1 $(SANITIZE) -o $@ test_q2spot.c q2spot.c

$(OUT)/%.o: %.c q2ui.h kb.h px.h bluenoise.inc cells.h ../patch/tokens.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@

# the firmware's own card folders, patch/shelf_rules.c's reserved[] (the list q2playd keeps a copy of), for page_app_local.c
$(OUT)/reserved.inc: ../patch/shelf_rules.c | $(OUT)
	awk '/reserved\[\] = \{/ { on = 1; sub(/.*= *\{/, "") } on { print } /\};/ { on = 0 }' $< | sed 's/ *};.*//' > $@
$(OUT)/page_app_local.o: $(OUT)/reserved.inc
$(OUT)/page_app_local.o: CFLAGS += -I$(OUT)

$(OUT)/wheel_accel.o: ../patch/wheel_accel.c ../patch/wheel_accel.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/list.o: ../patch/wheel_accel.h

# patch/peq.c, the payload's EQ engine, for the EQ page's band graph (eq_curve.c), built as the player builds it
# (PEQ_HOST: libc calls; player/Makefile)
PEQ_FLAGS := -I../patch -DPEQ_HOST -DPEQ_ROOT='""' -Wno-unused-parameter
$(OUT)/peq.o: ../patch/peq.c ../patch/peq.h ../patch/peq_types.h ../patch/theme.h | $(OUT)
	$(CC) $(CFLAGS) $(PEQ_FLAGS) -c $< -o $@

$(OUT)/eq_curve.o: eq_curve.c eq_curve.h ../patch/peq.h ../patch/peq_types.h | $(OUT)
	$(CC) $(CFLAGS) $(PEQ_FLAGS) -c $< -o $@

$(OUT)/page_eq.o: eq_curve.h ../patch/peq_types.h

# the engine's games (docs/ui-rewrite.md#games), compiled as they are over game_host.c's engine.h, and the payload's
# hash_bytes for their saves' seal
$(OUT)/hash.o: ../patch/hash.c ../patch/peq.h | $(OUT)
	$(CC) $(CFLAGS) $(PEQ_FLAGS) -c $< -o $@

$(OUT)/game_sudoku.o: ../patch/game_sudoku.c ../patch/game_sudoku_art.inc ../patch/engine.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/game_host.o $(OUT)/page_games.o: ../patch/engine.h

$(OUT)/player.o: ../patch/coda_rc_cmdq.h

$(OUT)/cells.o: cells_data.inc

$(OUT)/kb_prior.o: kb_ngram.inc

$(OUT):
	mkdir -p $@
