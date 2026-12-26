#
# Copyright (c) 2025 Yuichi Nakamura (@yunkya2)
#
# The MIT License (MIT)
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

CROSS = m68k-xelf-
CC = $(CROSS)gcc
AS = $(CROSS)gcc
LD = $(CROSS)gcc
AR = $(CROSS)ar
RANLIB = $(CROSS)ranlib

GIT_REPO_VERSION=$(shell git describe --tags --always)

CFLAGS = -Wall -Os -g $(INC) $(DEFS) -MMD -MP
CFLAGS += -DGIT_REPO_VERSION=\"$(GIT_REPO_VERSION)\"
ASFLAGS = -I. -MMD -MP
LDFLAGS =
LDFLAGS += -Wl,-Map,$(@:.x=.map) -specs=nano.specs

INC +=
DEFS +=

TARGET = bluefd68.x

all: $(TARGET)

# SRAM 常駐のメニュー。本体 (bluefd68.bin) を SRAM に置く部分に埋め込み、bluefd68.x で組み込む
MENU_CFLAGS = -m68000 -Os -Wall -ffreestanding -fomit-frame-pointer -fno-tree-loop-distribute-patterns
MENU_CFLAGS += -Wno-array-bounds -D__IOCS_INLINE__ -MMD -MP
MENU_OBJS = bluefd68_start.o bluefd68_main.o bluefd68_ui.o bluefd68_toolbox.o bluefd68_rompatch.o

bluefd68_main.o: bluefd68.c
	$(CC) $(MENU_CFLAGS) -c -o $@ $<

bluefd68_ui.o: bluefd68_ui.c
	$(CC) $(MENU_CFLAGS) -c -o $@ $<

bluefd68_toolbox.o: toolbox.c
	$(CC) $(MENU_CFLAGS) -c -o $@ $<

# xdfboot の rompatch に、ディスクの入れ替えキーを加える
bluefd68_rompatch.o: rompatch.S
	$(AS) $(ASFLAGS) -DSWAP_KEY -c -o $@ $<

bluefd68.bin: $(MENU_OBJS) bluefd68.ld
	$(CROSS)ld -T bluefd68.ld -Map bluefd68_body.map -o bluefd68.elf $(MENU_OBJS) `$(CC) -m68000 -print-libgcc-file-name`
	$(CROSS)objcopy -O binary bluefd68.elf $@

bluefd68_sram.o: bluefd68.bin

bluefd68.x: bluefd68_install.o bluefd68_sram.o
	$(LD) $(LDFLAGS) -o $@ $^ $(LIBS)

# メニューから起動できたことを確かめるディスク。CRC をシリアルに出して再起動する (sdcheck0 は再起動しない)。sdswap は入れ替えを見張る
sdcheck.x: sdcheck.o
	$(LD) $(LDFLAGS) -o $@ $^ $(LIBS)

# HALFLING には Halfling68k のリリースアーカイブを展開したディレクトリを指定する
sdcheck.xdf: SDCHECK_ARG = -r
sdswap.xdf: SDCHECK_ARG = -w
sdcheck.xdf sdcheck0.xdf sdswap.xdf: sdcheck.x
	@test -n "$(HALFLING)" || { echo "usage: make $@ HALFLING=<dir>"; exit 1; }
	rm -rf $@.disk && mkdir $@.disk
	cp sdcheck.x $@.disk/SDCHECK.X
	printf 'SDCHECK $(SDCHECK_ARG)\r\n' > $@.disk/AUTOEXEC.BAT
	python3 $(HALFLING)/mkxdf.py $@.disk $@ --label SDCHECK

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: %.S
	$(AS) $(ASFLAGS) -c -o $@ $<

DEPS = sdcheck.d
DEPS += bluefd68_start.d bluefd68_main.d bluefd68_ui.d bluefd68_toolbox.d bluefd68_rompatch.d bluefd68_sram.d bluefd68_install.d

clean:
	-rm -f $(DEPS) bluefd68.x sdcheck.x *.elf *.map *.o bluefd68.bin sdcheck.xdf sdcheck0.xdf sdswap.xdf
	-rm -rf sdcheck.xdf.disk sdcheck0.xdf.disk sdswap.xdf.disk

release:
	$(MAKE) clean
	$(MAKE) all
	./md2txtconv.py README.md
	iconv -f UTF-8 -t CP932 LICENSE > LICENSE.txt
	rm -f bluefd68-$(GIT_REPO_VERSION).zip
	zip bluefd68-$(GIT_REPO_VERSION).zip README.txt LICENSE.txt $(TARGET)

-include $(DEPS)

.PHONY: all clean release
