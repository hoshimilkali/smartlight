# vbpi (Raspberry Pi の GPIO から ISP で VB6816D を書く) のビルド (2026/12/29)
#
# Raspberry Pi 4 以前の上で: make          (hal_bcm.c、/dev/gpiomem)
# GPIO の無い PC で差分の処理だけを試す: make HAL=none   (apply と info だけが動く)
CC     ?= cc
CFLAGS ?= -O2 -Wall -Wextra
HAL    ?= bcm

SRCS = main.c isp.c patch.c sha256.c backup.c lang.c hal_$(HAL).c ../User/jlisp.c

vbpi: $(SRCS) hal.h isp.h patch.h sha256.h backup.h lang.h ../User/jlisp.h
	$(CC) $(CFLAGS) -o $@ $(SRCS)

clean:
	rm -f vbpi vbpi.exe
