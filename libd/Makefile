# q2libd (docs/libd.md). Built by Buildroot for the image (os/package/q2libd), against q2player's FFmpeg, the image's
# SQLite and its static q2-mbedtls (lyrics fetch's HTTPS), and by test/libd.py for this machine against its own FFmpeg
# and SQLite and tools/player.py's host mbedTLS.
OUT ?= build/host
CFLAGS ?= -O2
# MBEDTLS=PREFIX: a host mbedTLS (tools/player.py's) for a build here
LIBS ?= -lavformat -lavcodec -lavutil -lsqlite3 $(if $(MBEDTLS),-L$(MBEDTLS)/lib) -lmbedtls -lmbedx509 -lmbedcrypto
$(OUT)/q2libd: q2libd.c ../perm/q2perm.h | $(OUT)
	$(CC) -std=c11 -Wall -Wextra $(CFLAGS) -I../perm $(if $(SQLITE_INC),-isystem $(SQLITE_INC)) $(if $(MBEDTLS),-isystem $(MBEDTLS)/include) -o $@ q2libd.c $(LDFLAGS) $(LIBS) -pthread
$(OUT):
	mkdir -p $@
