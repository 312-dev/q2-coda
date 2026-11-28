# q2tuner and the q2radiofetch it runs (docs/tuner.md). Built by Buildroot for the image (os/package/q2tuner) and
# by test/tuner.py for this machine. The receiver is today's (patch/fmrx.c, patch/tuner_core.c), q2radiofetch today's
# program (patch/radiofetch.c, radiofetch_core.c) against libcurl.
OUT ?= build/host
CFLAGS ?= -O2
PATCH ?= ../patch
CURL_LIB ?= -lcurl
$(OUT)/q2tuner: q2tuner.c $(PATCH)/fmrx.c $(PATCH)/tuner_core.c $(PATCH)/fmrx.h $(PATCH)/tuner_core.h ../perm/q2perm.h | $(OUT)
	$(CC) -std=c11 -Wall -Wextra $(CFLAGS) -I$(PATCH) -I../perm -o $@ q2tuner.c $(PATCH)/fmrx.c $(PATCH)/tuner_core.c \
		$(LDFLAGS) -lm -lpthread
$(OUT)/q2radiofetch: $(PATCH)/radiofetch.c $(PATCH)/radiofetch_core.c $(PATCH)/radiofetch.h | $(OUT)
	$(CC) -DRF_HOST -Wall -Wextra -Wno-unused-parameter $(CFLAGS) -o $@ $(PATCH)/radiofetch.c $(PATCH)/radiofetch_core.c \
		$(LDFLAGS) -lm $(CURL_LIB)
$(OUT):
	mkdir -p $@
