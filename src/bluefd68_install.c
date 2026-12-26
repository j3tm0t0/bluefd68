/*
 * bluefd68 - BlueSCSI の SD カードにある XDF を選んで起動するメニューを SRAM に組み込む
 *
 * The MIT License (MIT)
 */

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <x68k/dos.h>
#include "bluefd68.h"

extern uint8_t bluefd68_image[];
extern uint8_t bluefd68_image_end[];

static void usage(void)
{
    printf("BlueFD68 version " GIT_REPO_VERSION "\n"
           "Usage: bluefd68 -i[<sec>]  : メニューを SRAM に組み込む (sec: 通常の起動へ進むまでの秒数 0-99、0 は待ち続ける)\n"
           "       bluefd68 -a [<xdf> [<xdf>]] : 何も押さないときに起動する XDF を決める (省略すると通常の起動)\n"
           "       bluefd68 -n <xdf> [<xdf>]   : 次の 1 回だけ、何も押さないときに起動する XDF を決める\n"
           "       bluefd68 -s         : 設定と前回の結果を表示する\n"
           "       bluefd68 -r         : メニューが減らしたメモリ容量を元に戻す (次の起動から有効)\n"
           "       bluefd68 -u         : メニューを SRAM から取り外す\n"
           "OPT.1 キーを押しながら起動すると、メニューを出さずに起動します\n");
    exit(1);
}

// 組み込みや取り外しの途中で止まっていても、やり直せるように判断する
static bool installed(void)
{
    return memcmp((void *)BLUEFD68_HEADER->magic, BLUEFD68_MAGIC, 8) == 0 &&
           (SRAM_RAMBOOT == BLUEFD68_ADDR || SRAM_USAGE == 2);
}

// メニューが使う SCSI IOCS の処理先を調べる (bluefd68.c の install_scsi_iocs と同じ手順。なければ 0)
static uint32_t find_scsi_rom(uint32_t *rom)
{
    static const uint32_t bases[] = { 0xfc0000, 0xea0020 };
    static const char *const ids[] = { "SCSIIN", "SCSIEX" };

    for (int i = 0; i < 2; i++) {
        uint32_t head[11];
        uint32_t mark[3];
        int j;
        for (j = 0; j < 11 && _dos_bus_err((void *)(bases[i] + j * 4), &head[j], 4) == 0; j++)
            ;
        if (j < 11 || memcmp((char *)head + 0x24, ids[i], 6) != 0) {
            continue;
        }
        if (head[0] < 0xea0020 || head[0] > 0xfffffe || (head[0] & 1)) {
            continue;
        }
        for (j = 0; j < 3 && _dos_bus_err((void *)(head[0] - 0x14 + j * 4), &mark[j], 4) == 0; j++)
            ;
        if (j == 3 && memcmp(mark, "SCSI", 4) == 0 &&
            mark[2] >= 0xea0020 && mark[2] <= 0xfffffe && !(mark[2] & 1)) {
            *rom = bases[i];
            return mark[2];
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || argv[1][0] != '-') {
        usage();
    }
    bool once = strcmp(argv[1], "-n") == 0;
    bool set_auto = once || strcmp(argv[1], "-a") == 0;
    if (argc > (set_auto ? 2 + BLUEFD68_AUTO_MAX : 2) || (once && argc < 3)) {
        usage();
    }

    _dos_super(0);

    if (strcmp(argv[1], "-u") == 0) {
        if (!installed()) {
            printf("メニューは組み込まれていません\n");
            return 1;
        }
        volatile struct bluefd68_header *h = BLUEFD68_HEADER;
        SRAM_WRITE_EN();
        if (h->mem_orig != 0 && SRAM_MEMSIZE == h->mem_set) {
            SRAM_MEMSIZE = h->mem_orig;
        }
        if (SRAM_BOOTDEV == 0xb000) {
            SRAM_BOOTDEV = h->old_bootdev;
        }
        SRAM_RAMBOOT = h->old_ramboot;
        SRAM_USAGE = h->old_usage;
        // 起動の設定を戻したあとで、見出しと本体を消す
        uint32_t size = h->length;
        size = size > BLUEFD68_END - BLUEFD68_ADDR ? sizeof(*h) : bluefd68_image_end - bluefd68_image - ((struct bluefd68_header *)bluefd68_image)->length + size;
        if (size > BLUEFD68_END - BLUEFD68_ADDR) {
            size = BLUEFD68_END - BLUEFD68_ADDR;
        }
        for (uint32_t i = 0; i < size; i++) {
            ((volatile uint8_t *)h)[i] = 0;
        }
        SRAM_WRITE_DIS();
        printf("メニューを取り外しました\n");
        return 0;
    }

    uint32_t rom = 0;
    uint32_t handler = find_scsi_rom(&rom);
    if (strcmp(argv[1], "-s") == 0) {
        if (handler == 0) {
            printf("SCSI ROM: not found\n");
        } else {
            printf("SCSI ROM: %06lX, IOCS: %06lX [", (unsigned long)rom, (unsigned long)handler);
            for (int i = 0; i < 8; i++) {
                printf("%s%04X", i ? " " : "", ((uint16_t *)handler)[i]);
            }
            printf("]\n");
        }
    }

    if (set_auto || strcmp(argv[1], "-s") == 0) {
        volatile struct bluefd68_header *h = BLUEFD68_HEADER;
        if (!installed()) {
            printf("メニューは組み込まれていません\n");
            return 1;
        }
        if (set_auto) {
            char name[BLUEFD68_AUTO_MAX][34];
            memset(name, 0, sizeof(name));
            for (int i = 2; i < argc; i++) {
                if (strlen(argv[i]) > 32) {
                    printf("ファイル名が長すぎます (32 バイトまで)\n");
                    return 1;
                }
                strcpy(name[i - 2], argv[i]);
            }
            SRAM_WRITE_EN();
            for (uint32_t i = 0; i < sizeof(name); i++) {
                ((volatile char *)h->auto_name)[i] = ((char *)name)[i];
            }
            h->auto_once = once;
            SRAM_WRITE_DIS();
        }
        static const char *const results[] = {
            "none", "xdf boot", "normal boot", "no SCSI ROM", "BlueSCSI not found", "list error",
            "no XDF", "auto boot XDF not found", "not enough memory", "read error",
            "stopped in the menu", "skipped (stopped last time)", "not a bootable disk",
        };
        printf("auto boot: [%.33s] [%.33s]%s\n", (char *)h->auto_name[0], (char *)h->auto_name[1],
               h->auto_once ? " (once)" : "");
        printf("last result: %s\n", h->result < sizeof(results) / sizeof(results[0]) ? results[h->result] : "?");
        printf("memory size: %06lX, timeout: %d\n", (unsigned long)SRAM_MEMSIZE, h->timeout);
        return 0;
    }

    if (strcmp(argv[1], "-r") == 0) {
        volatile struct bluefd68_header *h = BLUEFD68_HEADER;
        if (!installed() || h->mem_orig == 0 || SRAM_MEMSIZE != h->mem_set) {
            printf("メモリ容量は減らされていません\n");
            return 1;
        }
        SRAM_WRITE_EN();
        SRAM_MEMSIZE = h->mem_orig;
        h->mem_orig = 0;
        SRAM_WRITE_DIS();
        printf("メモリ容量を元に戻しました。次の起動から有効です\n");
        return 0;
    }

    if (argv[1][1] != 'i') {
        usage();
    }
    struct bluefd68_header *img = (struct bluefd68_header *)bluefd68_image;
    if (argv[1][2] != '\0') {
        char *end;
        long sec = strtol(&argv[1][2], &end, 10);
        if (*end != '\0' || sec < 0 || sec > 99) {
            usage();
        }
        img->timeout = sec;
    }

    if (handler == 0) {
        printf("SCSI ROM が見つかりません\n");
        return 1;
    }

    uint32_t size = bluefd68_image_end - bluefd68_image;
    if (size > BLUEFD68_END - BLUEFD68_ADDR) {
        printf("メニューが大きすぎて SRAM に入りません\n");
        return 1;
    }
    if (installed()) {                      // 更新なら、最初に組み込んだときの設定を引き継ぐ
        img->old_bootdev = BLUEFD68_HEADER->old_bootdev;
        img->old_ramboot = BLUEFD68_HEADER->old_ramboot;
        img->old_usage = BLUEFD68_HEADER->old_usage;
        img->mem_orig = BLUEFD68_HEADER->mem_orig;
        img->mem_set = BLUEFD68_HEADER->mem_set;
        if (argv[1][2] == '\0') {
            img->timeout = BLUEFD68_HEADER->timeout;
        }
        img->auto_once = BLUEFD68_HEADER->auto_once;
        memcpy(img->auto_name, (void *)BLUEFD68_HEADER->auto_name, sizeof(img->auto_name));
    } else {
        if (SRAM_USAGE != 0) {
            printf("SRAM はほかの用途で使用中です (種別 %d)\n", SRAM_USAGE);
            return 1;
        }
        img->old_bootdev = SRAM_BOOTDEV;
        img->old_ramboot = SRAM_RAMBOOT;
        img->old_usage = SRAM_USAGE;
    }
    const uint8_t *body = bluefd68_image_end - ((img->length + 1) & ~1);
    img->sum = 0;
    for (uint32_t i = 0; i < img->length; i++) {
        img->sum += body[i];
    }

    volatile uint8_t *sram = (volatile uint8_t *)BLUEFD68_ADDR;
    SRAM_WRITE_EN();
    SRAM_BOOTDEV = img->old_bootdev;        // 書き終わるまではメニューから起動しない
    for (uint32_t i = 0; i < size; i++) {
        sram[i] = bluefd68_image[i];
    }
    bool ok = memcmp((void *)sram, bluefd68_image, size) == 0;
    if (ok) {
        SRAM_USAGE = 2;
        SRAM_RAMBOOT = BLUEFD68_ADDR;
        SRAM_BOOTDEV = 0xb000;
    }
    SRAM_WRITE_DIS();
    if (!ok) {
        printf("SRAM に書き込めませんでした\n");
        return 1;
    }
    printf("メニューを組み込みました (%lu バイト)。次の起動から有効です\n", (unsigned long)size);
    return 0;
}
