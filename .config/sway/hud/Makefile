CC      := gcc
CFLAGS  := -O2 -Wall -Wextra -Wno-unused-parameter $(shell pkg-config --cflags wayland-client cairo pangocairo)
LDFLAGS := $(shell pkg-config --libs wayland-client cairo pangocairo) -lm

XDG_XML   := /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
LAYER_XML := wlr-layer-shell-unstable-v1.xml

GEN_HDRS := xdg-shell-client-protocol.h wlr-layer-shell-unstable-v1-client-protocol.h
GEN_SRCS := xdg-shell-protocol.c wlr-layer-shell-unstable-v1-protocol.c

all: cyberpunk-hud

xdg-shell-client-protocol.h: $(XDG_XML)
	wayland-scanner client-header $< $@

xdg-shell-protocol.c: $(XDG_XML)
	wayland-scanner private-code $< $@

wlr-layer-shell-unstable-v1-client-protocol.h: $(LAYER_XML)
	wayland-scanner client-header $< $@

wlr-layer-shell-unstable-v1-protocol.c: $(LAYER_XML)
	wayland-scanner private-code $< $@

cyberpunk-hud: cyberpunk-hud.c $(GEN_HDRS) $(GEN_SRCS)
	$(CC) $(CFLAGS) -o $@ cyberpunk-hud.c $(GEN_SRCS) $(LDFLAGS)

clean:
	rm -f cyberpunk-hud $(GEN_HDRS) $(GEN_SRCS)

.PHONY: all clean
