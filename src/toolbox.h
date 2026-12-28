/*
 * BlueSCSI Toolbox のコマンドを X68000 の SCSI IOCS から送る
 * (C ライブラリと DOS コールを使わないので、OS の起動前でも使える)
 *
 * The MIT License (MIT)
 */
#ifndef TOOLBOX_H
#define TOOLBOX_H

#include <stdint.h>

#define TB_ENTRY_SIZE   40
#define TB_MAX_FILES    100
#define TB_BLOCK        4096        // 読み込みの単位
#define TB_MAX_BLOCKS   16          // 1 回で読めるブロック数の上限 (BlueSCSI のバッファ 64KB)

#define TB_PATH_SIZE    64          // フォルダ名の長さの上限 (終わりの 0 を含む)

#define TB_CLOSE_ALL    0xff

#define TB_ERR_SELECT   -1          // 応答なし (その ID に装置がない)
#define TB_ERR_FATAL    -2          // 転送の途中で失敗 (バスが解放されていない可能性あり)

struct tb_entry {                   // 0xD0 で得られる 1 件分
    uint8_t index;
    uint8_t is_file;
    char name[33];
    uint8_t size[5];
};

struct tb_error {                   // 最後に失敗した場所
    uint8_t cmd;
    uint8_t status;
    int8_t phase;                   // -1 ならタイムアウト
    int32_t result;
};
extern struct tb_error tb_error;

int tb_is_toolbox(int id);
int tb_find(int own_id);
int tb_count(int id);
int tb_list(int id, struct tb_entry *entry, int count);
int tb_max_blocks(int id);
int tb_has_dirs(int id);
int tb_get_dir(int id, char *path);
int tb_set_dir(int id, const char *path);
int tb_read(int id, int index, uint32_t block, int nblocks, void *buf, int len, int dma);
int tb_create(int id, const char *name);
int tb_append(int id, const void *buf, int len, int dma);
int tb_create_end(int id);
int tb_write_open(int id, int index, int slot);
uint32_t tb_size(const struct tb_entry *e);     // 4GB 以上なら 0xffffffff

#endif
