/*
 * BlueSCSI Toolbox のコマンドを X68000 の SCSI IOCS から送る
 *
 * The MIT License (MIT)
 */

#include <stddef.h>
#include <x68k/iocs.h>
#include "toolbox.h"

#define PHASE_REQ       0x80
#define PHASE_MASK      0x07
#define PHASE_DATAOUT   0
#define PHASE_DATAIN    1
#define PHASE_STATUS    3
#define PHASE_MSGIN     7

#define TIMEOUT         1000        // 10秒 (1/100秒単位)

struct tb_error tb_error;

// REQ を待ってバスフェーズを返す (タイムアウトなら -1)
static int wait_phase(void)
{
    int start = _iocs_ontime().sec;
    for (;;) {
        int p = _iocs_s_phase();
        if (p & PHASE_REQ) {
            return p & PHASE_MASK;
        }
        int t = _iocs_ontime().sec - start;
        if (t < 0 || t > TIMEOUT) {     // 日付が変わった場合も打ち切る
            return -1;
        }
    }
}

// コマンドを 1 つ実行して SCSI ステータスを返す
// len には装置が返すバイト数をちょうど指定すること。負なら装置に -len バイトを送る
static int command(int id, const uint8_t *cdb, int cdblen, void *data, int len, int dma)
{
    uint8_t status = 0xff;
    uint8_t msg = 0xff;
    int got_data = 0;
    int phase = 0;
    int r;

    if ((r = _iocs_s_select(id)) != 0) {
        return TB_ERR_SELECT;
    }
    if ((r = _iocs_s_cmdout(cdblen, cdb)) != -1) {
        for (;;) {
            phase = wait_phase();
            if (phase == PHASE_DATAIN && !got_data && len > 0) {
                r = dma ? _iocs_s_datain(len, data) : _iocs_s_dataini(len, data);
                got_data = 1;
                if (r != 0) {
                    break;
                }
            } else if (phase == PHASE_DATAOUT && !got_data && len < 0) {
                r = dma ? _iocs_s_dataout(-len, data) : _iocs_s_dataouti(-len, data);
                got_data = 1;
                if (r != 0) {
                    break;
                }
            } else if (phase == PHASE_STATUS && status == 0xff) {
                if ((r = _iocs_s_stsin(&status)) != 0) {
                    break;
                }
            } else if (phase == PHASE_MSGIN && status != 0xff) {
                if ((r = _iocs_s_msgin(&msg)) != 0) {
                    break;
                }
                if (status == 0 && len != 0 && !got_data) {
                    break;
                }
                return status & 0x3e;
            } else {
                break;
            }
        }
    }
    tb_error.cmd = cdb[0];
    tb_error.status = status;
    tb_error.phase = phase;
    tb_error.result = r;
    return TB_ERR_FATAL;
}

// コマンドを実行し、CHECK CONDITION ならセンスを読んで 1 回だけやり直す
static int command_retry(int id, const uint8_t *cdb, int cdblen, void *data, int len, int dma)
{
    int r = command(id, cdb, cdblen, data, len, dma);
    if (r == 0x02) {
        static const uint8_t cdb_sense[6] = { 0x03, 0, 0, 0, 8, 0 };
        uint8_t sense[8];
        r = command(id, cdb_sense, 6, sense, sizeof(sense), 0);
        if (r >= 0) {
            r = command(id, cdb, cdblen, data, len, dma);
        }
    }
    return r;
}

// BlueSCSI の Toolbox が有効か調べる (1:有効 0:無効 負:エラー)
// 他の装置に独自コマンドを送らないように、標準の MODE SENSE で確認する
int tb_is_toolbox(int id)
{
    static const char mark[] = "BlueSCSI";
    uint8_t cdb[6] = { 0x1a, 0x08, 0x31, 0, 1, 0 };
    uint8_t buf[256];

    int r = command_retry(id, cdb, 6, buf, 1, 0);   // まず全体の長さだけを読む
    if (r != 0) {
        return r < 0 ? r : 0;
    }
    int len = buf[0] + 1;
    if (len < 4 + 2 + 8 || len > 255) {
        return 0;
    }
    cdb[4] = len;
    r = command_retry(id, cdb, 6, buf, len, 0);
    if (r != 0) {
        return r < 0 ? r : 0;
    }
    int page = 4 + buf[3];                          // ブロックディスクリプタを飛ばす
    if (page + 2 + 8 > len || (buf[page] & 0x3f) != 0x31) {
        return 0;
    }
    for (int i = 0; i < 8; i++) {
        if (buf[page + 2 + i] != mark[i]) {
            return 0;
        }
    }
    return 1;
}

// Toolbox が使える最初の ID を返す (なければ TB_ERR_SELECT)
int tb_find(int own_id)
{
    for (int id = 0; id < 8; id++) {
        if (id != own_id) {
            int r = tb_is_toolbox(id);
            if (r > 0) {
                return id;
            } else if (r == TB_ERR_FATAL) {
                return r;
            }
        }
    }
    return TB_ERR_SELECT;
}

// 共有ディレクトリのファイル数を返す
int tb_count(int id)
{
    const uint8_t cdb[10] = { 0xd2 };
    uint8_t count;
    int r = command_retry(id, cdb, 10, &count, 1, 0);
    return r == 0 && count <= TB_MAX_FILES ? count : TB_ERR_FATAL;
}

int tb_list(int id, struct tb_entry *entry, int count)
{
    const uint8_t cdb[10] = { 0xd0 };
    return count == 0 ? 0 : command_retry(id, cdb, 10, entry, count * TB_ENTRY_SIZE, 0);
}

// 使える機能を返す (負:エラー)
static int capabilities(int id)
{
    const uint8_t cdb[10] = { 0xd9, 1, 0, 0, 0, 0, 0, 0, 8, 0 };
    uint8_t cap[8];
    int r = command_retry(id, cdb, 10, cap, 8, 0);
    if (r != 0) {
        return r < 0 ? r : 0;
    }
    // 古い版は同じコマンドで装置の種類の一覧を返すので、予約領域が 0 であることも確認する
    for (int i = 2; i < 8; i++) {
        if (cap[i] != 0) {
            return 0;
        }
    }
    return (cap[1] & 0xf8) == 0 ? cap[1] : 0;
}

// 1 回で読めるブロック数を返す (負:エラー)
int tb_max_blocks(int id)
{
    int cap = capabilities(id);
    return cap < 0 ? cap : (cap & 1) ? TB_MAX_BLOCKS : 1;
}

// 見るフォルダを切り替えられるか (負:エラー)
int tb_has_dirs(int id)
{
    int cap = capabilities(id);
    return cap < 0 ? cap : (cap & 4) != 0;
}

// 今見ているフォルダを path (TB_PATH_SIZE バイト) に入れる
int tb_get_dir(int id, char *path)
{
    const uint8_t cdb[10] = { 0xd9, 3, 0, 0, 0, 0, 0, 0, TB_PATH_SIZE, 0 };
    int r = command_retry(id, cdb, 10, path, TB_PATH_SIZE, 0);
    path[TB_PATH_SIZE - 1] = '\0';
    return r;
}

// 見るフォルダを切り替える。空の文字列なら既定のフォルダに戻す
int tb_set_dir(int id, const char *path)
{
    uint8_t cdb[10] = { 0xd9, 2 };
    int len = 1;
    while (path[len - 1] != '\0') {
        len++;
    }
    cdb[8] = len;
    return command_retry(id, cdb, 10, (void *)path, -len, 0);
}

// ファイルを読む。ブロック 0 でファイルが開くので、必ず先頭から順に読むこと
int tb_read(int id, int index, uint32_t block, int nblocks, void *buf, int len, int dma)
{
    const uint8_t cdb[10] = { 0xd1, index, block >> 24, block >> 16, block >> 8, block, nblocks };
    return command_retry(id, cdb, 10, buf, len, dma);
}

// index 番のファイルを、書き込み用に slot 番で開く (書き込みに対応したファームだけ。0 以外なら書き込めない)
// slot が TB_CLOSE_ALL なら、開いているものをすべて閉じる
int tb_write_open(int id, int index, int slot)
{
    const uint8_t cdb[10] = { 0xd9, 0x40, index, slot };
    return command_retry(id, cdb, 10, NULL, 0, 0);
}

// 今見ているフォルダに、name (32 バイトまで) のファイルを作る。同じ名前のファイルがあると中身が消える
int tb_create(int id, const char *name)
{
    const uint8_t cdb[10] = { 0xd3 };
    char buf[33];
    int i = 0;
    for (; i < 32 && name[i] != '\0'; i++) {
        buf[i] = name[i];
    }
    for (; i < 33; i++) {
        buf[i] = '\0';
    }
    return command_retry(id, cdb, 10, buf, -33, 0);
}

// 作ったファイルの終わりに len バイト (512 の倍数) を足す
int tb_append(int id, const void *buf, int len, int dma)
{
    const uint8_t cdb[10] = { 0xd4, len >> 8, len };
    return command_retry(id, cdb, 10, (void *)buf, -len, dma);
}

int tb_create_end(int id)
{
    const uint8_t cdb[10] = { 0xd5 };
    return command_retry(id, cdb, 10, NULL, 0, 0);
}

uint32_t tb_size(const struct tb_entry *e)
{
    if (e->size[0]) {
        return 0xffffffff;
    }
    return ((uint32_t)e->size[1] << 24) | ((uint32_t)e->size[2] << 16) |
           ((uint32_t)e->size[3] << 8) | e->size[4];
}
