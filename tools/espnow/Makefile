# SPDX-License-Identifier: MIT
DRIVER = ../../components/cedarmac
OUT ?= ../../build-espnow
CFLAGS ?= -Os -Wall -Wextra

all: $(OUT)/espnow $(OUT)/run.sh

$(OUT)/espnow: espnow.c monitor.c monitor.h $(DRIVER)/now_frame.c $(DRIVER)/now_frame.h
	mkdir -p $(OUT)
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=gnu17 -I$(DRIVER) espnow.c monitor.c \
	    $(DRIVER)/now_frame.c $(LDFLAGS) -o $@

$(OUT)/run.sh: run.sh
	mkdir -p $(OUT)
	install -m 755 $< $@

.PHONY: all
