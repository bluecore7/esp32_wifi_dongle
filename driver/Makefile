# SPDX-License-Identifier: GPL-2.0
# Out-of-tree Kbuild Makefile for esp32_dongle.ko
# Uses ccflags-y (compatible with Linux 5.15 through 7.x; EXTRA_CFLAGS removed in 6.17+)

MODULE_NAME := esp32_dongle
obj-m += $(MODULE_NAME).o
$(MODULE_NAME)-y := esp32_main.o esp32_mux.o esp32_wifi.o esp32_bt.o

ccflags-y += -I$(src) -I$(src)/../proto -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare

KVER ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KVER)/build
PWD  := $(shell pwd)

.PHONY: all clean install modules_install

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

modules_install:
	$(MAKE) -C $(KDIR) M=$(PWD) modules_install
	depmod -a $(KVER)

install: modules_install
