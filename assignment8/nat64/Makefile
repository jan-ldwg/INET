CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu11 -Wall -Wextra

.PHONY: all clean

all: nat64-dpdk

nat64-dpdk: nat64.dpdk.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $$(pkg-config --cflags libdpdk) $(LDFLAGS) $< \
	    $$(pkg-config --libs libdpdk) $(LDLIBS) -o $@

clean:
	$(RM) nat64-dpdk
