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

GIT_REPO_VERSION=$(shell git describe --tags --always)

B = build
TARGET = $(B)/bluefd68.x

CFLAGS = -Wall -Os -g -Isrc -MMD -MP
CFLAGS += -DGIT_REPO_VERSION=\"$(GIT_REPO_VERSION)\"
ASFLAGS = -Isrc -Wa,-I$(B) -MMD -MP
LDFLAGS = -Wl,-Map,$(@:.x=.map) -specs=nano.specs

all: $(TARGET)

$(shell mkdir -p $(B))

# SRAM 常駐のメニュー。本体 (bluefd68.bin) を SRAM に置く部分に埋め込み、bluefd68.x で組み込む
MENU_CFLAGS = -m68000 -Os -Wall -ffreestanding -fomit-frame-pointer -fno-tree-loop-distribute-patterns
MENU_CFLAGS += -Wno-array-bounds -D__IOCS_INLINE__ -MMD -MP
MENU_OBJS = $(addprefix $(B)/,bluefd68_start.o bluefd68.o bluefd68_ui.o toolbox.o rompatch.o)

$(B)/bluefd68.o $(B)/bluefd68_ui.o $(B)/toolbox.o: $(B)/%.o: src/%.c
	$(CC) $(MENU_CFLAGS) -c -o $@ $<

# xdfboot の rompatch に、ディスクの入れ替えキーを加える
$(B)/rompatch.o: ASFLAGS += -DSWAP_KEY

$(B)/bluefd68.bin: $(MENU_OBJS) src/bluefd68.ld
	$(CROSS)ld -T src/bluefd68.ld -Map $(B)/bluefd68_body.map -o $(B)/bluefd68.elf $(MENU_OBJS) `$(CC) -m68000 -print-libgcc-file-name`
	$(CROSS)objcopy -O binary $(B)/bluefd68.elf $@

$(B)/bluefd68.pak: $(B)/bluefd68.bin tools/pack.py
	python3 tools/pack.py $< $@

$(B)/bluefd68_sram.o: $(B)/bluefd68.pak

$(B)/bluefd68.x: $(B)/bluefd68_install.o $(B)/bluefd68_sram.o
	$(LD) $(LDFLAGS) -o $@ $^

# 試験用のディスク。メニューから起動できたことを確かめ、CRC をシリアルに出す (sdcheck は再起動する。sdswap は入れ替えを見張る)
# HALFLING には Halfling68k のリリースアーカイブを展開したディレクトリを指定する
testdisks: $(B)/sdcheck.xdf $(B)/sdcheck0.xdf $(B)/sdswap.xdf $(B)/sdwrite.xdf

$(B)/sdcheck.x: $(B)/sdcheck.o
	$(LD) $(LDFLAGS) -o $@ $^

$(B)/sdcheck.xdf: SDCHECK_ARG = -r
$(B)/sdswap.xdf: SDCHECK_ARG = -w
$(B)/sdwrite.xdf: SDCHECK_ARG = -s
$(B)/sdcheck.xdf $(B)/sdcheck0.xdf $(B)/sdswap.xdf $(B)/sdwrite.xdf: $(B)/sdcheck.x
	@test -n "$(HALFLING)" || { echo "usage: make testdisks HALFLING=<dir>"; exit 1; }
	rm -rf $@.disk && mkdir $@.disk
	cp $(B)/sdcheck.x $@.disk/SDCHECK.X
	printf 'SDCHECK $(SDCHECK_ARG)\r\n' > $@.disk/AUTOEXEC.BAT
	python3 $(HALFLING)/mkxdf.py $@.disk $@ --label SDCHECK

$(B)/%.o: src/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%.o: tests/%.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/%.o: src/%.S
	$(AS) $(ASFLAGS) -c -o $@ $<

clean:
	-rm -rf $(B)

release:
	$(MAKE) clean
	$(MAKE) all
	cp README.md $(B)/README.md
	cd $(B) && python3 ../tools/md2txtconv.py README.md
	iconv -f UTF-8 -t CP932 LICENSE > $(B)/LICENSE.txt
	mkdir $(B)/zip
	cp $(TARGET) $(B)/zip/BLUEFD68.X
	mv $(B)/README.txt $(B)/LICENSE.txt $(B)/zip/
	cd $(B)/zip && zip ../bluefd68-$(GIT_REPO_VERSION).zip BLUEFD68.X README.txt LICENSE.txt

-include $(wildcard $(B)/*.d)

.PHONY: all clean release testdisks
