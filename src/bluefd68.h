/*
 * bluefd68 - SRAM の先頭に置く見出し (bluefd68_sram.S と同じ並びにすること)
 *
 * The MIT License (MIT)
 */
#ifndef BLUEFD68_H
#define BLUEFD68_H

#include <stdint.h>

#define SRAM_MEMSIZE    (*(volatile uint32_t *)0xed0008)    // メモリ容量
#define SRAM_RAMBOOT    (*(volatile uint32_t *)0xed0010)    // SRAM 起動の番地
#define SRAM_BOOTDEV    (*(volatile uint16_t *)0xed0018)    // 起動装置
#define SRAM_USAGE      (*(volatile uint8_t *)0xed002d)     // SRAM の用途 (0:未使用 1:SRAMDISK 2:プログラム)
#define SRAM_WRITE_EN() (*(volatile uint8_t *)0xe8e00d = 0x31)
#define SRAM_WRITE_DIS() (*(volatile uint8_t *)0xe8e00d = 0x00)

#define BLUEFD68_ADDR     0xed0100
#define BLUEFD68_END      0xed4000
#define BLUEFD68_MAGIC  "SDMENU01"      // 改名前 (sdmenu) に組み込んだものも更新・取り外しできるように変えない

#define BLUEFD68_AUTO_MAX 2

enum {
    BLUEFD68_R_NONE,                  // まだ動いていない
    BLUEFD68_R_BOOT,                  // XDF を起動した
    BLUEFD68_R_NORMAL,                // 通常の起動に進んだ
    BLUEFD68_R_NO_SCSI,               // SCSI ROM が見つからない
    BLUEFD68_R_NO_BLUESCSI,           // BlueSCSI が見つからない
    BLUEFD68_R_LIST_ERROR,            // 一覧を読めない
    BLUEFD68_R_NO_XDF,                // XDF が 1 つもない
    BLUEFD68_R_AUTO_NOT_FOUND,        // 自動起動の XDF が見つからない
    BLUEFD68_R_NO_MEMORY,             // メモリが足りない
    BLUEFD68_R_READ_ERROR,            // XDF を読めない
    BLUEFD68_R_STARTED,               // SCSI の処理中 (残っていれば、そこで止まった)
    BLUEFD68_R_SKIPPED,               // 前回途中で止まったので、メニューを出さなかった
    BLUEFD68_R_NOT_BOOTABLE,          // 起動できるディスクではない
};

struct bluefd68_header {
    uint16_t branch;                // 先頭の 1 バイトが 0x60 でないと ROM が起動しない
    char magic[8];
    uint16_t old_bootdev;           // 組み込む前の設定 (取り外すときに戻す)
    uint32_t old_ramboot;
    uint8_t old_usage;
    uint8_t timeout;                // 何も押さないときに通常の起動へ進むまでの秒数 (0:待ち続ける)
    uint32_t mem_orig;              // 減らす前のメモリ容量 (0:減らしていない)
    uint32_t mem_set;               // 減らしたあとのメモリ容量
    uint32_t length;                // 本体の長さ
    uint32_t sum;                   // 本体のバイトの和
    uint8_t auto_once;              // 1: 自動起動は次の 1 回だけ
    uint8_t result;                 // 前回のメニューの結果 (BLUEFD68_R_xxx)
    char auto_name[BLUEFD68_AUTO_MAX][34];    // 何も押さないときに起動する XDF (空なら通常の起動)
} __attribute__((packed, aligned(2)));

#define BLUEFD68_HEADER   ((volatile struct bluefd68_header *)BLUEFD68_ADDR)

#endif
