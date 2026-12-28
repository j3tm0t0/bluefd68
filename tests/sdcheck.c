/*
 * sdcheck - メニューから起動した FD の中身を IOCS で全部読み、CRC32 を画面とシリアルに出す
 *
 * -r を付けると、表示したあと再起動する。
 * -s を付けると、代わりに書き込みを試す。
 * -w を付けると、代わりにディスクの入れ替えとキー入力を見張って表示する (E キーで排出、L で排出禁止、U で許可)。
 * ディスクは最後のセクタの先頭 1 文字で区別する。
 *
 * The MIT License (MIT)
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <x68k/dos.h>
#include <x68k/iocs.h>

static uint32_t crctab[256];
static uint8_t buf[8 * 1024];

static void send(int c)
{
    int t = _iocs_ontime().sec;
    while (_iocs_osns232c() == 0) {                         // 送れないときは 1 秒であきらめる
        if ((unsigned)(_iocs_ontime().sec - t) > 100) {
            return;
        }
    }
    _iocs_out232c(c);
}

static void out(const char *s)
{
    printf("%s", s);
    fflush(stdout);
    for (; *s; s++) {
        if (*s == '\n') {
            send('\r');
        }
        send(*s);
    }
}

static void watch(void)
{
    char msg[80], old[2] = { 0, 0 };

    out("sdcheck: watch\n");
    while (1) {
        for (int drive = 0; drive < 2; drive++) {
            int pda = 0x9070 | (drive << 8);
            int changed = (_iocs_b_drvchk(pda, 8) & 0xff) == 0xff;
            char c = '-';
            if ((_iocs_b_drvchk(pda, 0) & 2) && (_iocs_b_read(pda, 0x034c0108, 1024, buf) & 0xc0000000) == 0) {
                c = buf[0];
            }
            if (changed || c != old[drive]) {
                snprintf(msg, sizeof(msg), "drive %d: %c%s\n", drive, c, changed ? " changed" : "");
                out(msg);
                old[drive] = c;
            }
        }
        if (_iocs_b_keysns()) {
            int key = _iocs_b_keyinp();
            snprintf(msg, sizeof(msg), "key %02X\n", (key >> 8) & 0x7f);
            out(msg);
            if ((key & 0xff) == 'e') {
                _iocs_b_drvchk(0x9070, 1);
            }
            if ((key & 0xff) == 'l' || (key & 0xff) == 'u') {
                _iocs_b_drvchk(0x9070, (key & 0xff) == 'l' ? 2 : 3);
            }
        }
    }
}

// いろいろな位置と長さで書き、読み直して比べる (試験側は、書いたあとの XDF を同じ内容と比べる)
static void write_test(void)
{
    static const struct { int drive, pos, len; } w[] = {
        { 0, 0x034c0108, 1024 }, { 0, 0x03280003, 8 * 1024 }, { 0, 0x03290001, 100 }, { 0, 0x032a0107, 1500 }, { 0, 0x034c0108, 2048 }, { 1, 0x03300001, 1024 }, { 0, 0x03100002, 20 * 1024 },
    };
    static uint8_t back[20 * 1024], buf[20 * 1024];
    char msg[80];
    char *p = msg + sprintf(msg, "write: ");
    for (int i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
        int pda = 0x9070 | (w[i].drive << 8);
        for (int j = 0; j < w[i].len; j++) {
            buf[j] = i * 37 + j * 7 + (j >> 8);
        }
        int err = _iocs_b_write(pda, w[i].pos, w[i].len, buf) & 0xc0000000;
        memset(back, 0, sizeof(back));
        if (!err) {
            _iocs_b_read(pda, w[i].pos, w[i].len, back);
        }
        *p++ = err ? 'E' : memcmp(buf, back, w[i].len) ? '!' : 'W';
    }
    // 破損データの読み書きも、普通の読み書きと同じに働く (このトラックは次のフォーマットで消える)
    {
        static uint8_t deleted[1024];
        for (int j = 0; j < 1024; j++) {
            deleted[j] = j * 5 + 1;
            back[j] = 0;
        }
        int err = _iocs_b_writed(0x9070, 0x03200103, 1024, deleted) & 0xc0000000;
        _iocs_b_readdl(0x9070, 0x03200103, 1024, back);
        int same = 1;
        for (int j = 0; j < 1024; j++) {
            same &= back[j] == deleted[j];
        }
        *p++ = err ? 'E' : same ? 'D' : '!';
    }

    // フォーマット: 1 トラックを 0xe5 で埋める。セクタ長や番号が標準と違うものは断る
    for (int i = 0; i < 3; i++) {
        static uint8_t id[8][4];
        for (int j = 0; j < 8; j++) {
            id[j][0] = 0x20;
            id[j][1] = 1;
            id[j][2] = (j * 3) % 8 + 1 + (i == 1);
            id[j][3] = 3;
        }
        int err = _iocs_b_format(0x9070, (i == 2 ? 0x02200100 : 0x03200100) | 0xe5, sizeof(id), id) & 0xc0000000;
        _iocs_b_read(0x9070, 0x03200101, 8 * 1024, back);
        int same = 1;
        for (int j = 0; j < 8 * 1024; j++) {
            same &= back[j] == 0xe5;
        }
        *p++ = err ? 'E' : same ? 'F' : '!';
    }
    strcpy(p, "\n");
    out(msg);
}

int main(int argc, char **argv)
{
    char msg[80];

    if (argc > 1 && strcmp(argv[1], "-s") == 0) {
        write_test();
        out("sdcheck: done\n");
        return 0;
    }

    if (argc > 1 && strcmp(argv[1], "-w") == 0) {
        watch();
    }

    for (int i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1) ? (c >> 1) ^ 0xedb88320 : c >> 1;
        }
        crctab[i] = c;
    }

    snprintf(msg, sizeof(msg), "\nsdcheck: memory size %06lX\n", (unsigned long)_iocs_b_lpeek((void *)0xed0008));
    out(msg);
    for (int drive = 0; drive < 2; drive++) {
        uint32_t crc = 0xffffffff;
        int err = 0;
        for (int track = 0; track < 77 * 2 && err == 0; track++) {
            int pos = 0x03000001 | ((track / 2) << 16) | ((track & 1) << 8);
            err = _iocs_b_read(0x9070 | (drive << 8), pos, sizeof(buf), buf) & 0xc0000000;
            for (int i = 0; i < sizeof(buf); i++) {
                crc = crctab[(uint8_t)(crc ^ buf[i])] ^ (crc >> 8);
            }
        }
        if (err) {
            snprintf(msg, sizeof(msg), "drive %d: no disk\n", drive);
        } else {
            snprintf(msg, sizeof(msg), "drive %d: crc32 %08lX\n", drive, (unsigned long)~crc);
        }
        out(msg);
    }
    // 範囲外の読み出しは、メモリに触らずにエラーになるか (R:読めた E:エラー !:メモリが変わった)
    static const struct { int pos, len; } range[] = {
        { 0x034c0108, 1024 }, { 0x034c0108, 1025 }, { 0x034c0108, 2048 }, { 0x034d0001, 1024 }, { 0x03ff0001, 1024 }, { 0x03000001, 0 },
    };
    char *p = msg + snprintf(msg, sizeof(msg), "range: ");
    for (int i = 0; i < sizeof(range) / sizeof(range[0]); i++) {
        memset(buf, 0xa5, sizeof(buf));
        int err = _iocs_b_read(0x9070, range[i].pos, range[i].len, buf) & 0xc0000000;
        int changed = 0;
        for (int j = err ? 0 : range[i].len; j < sizeof(buf); j++) {
            changed |= buf[j] != 0xa5;
        }
        *p++ = changed ? '!' : err ? 'E' : 'R';
    }
    strcpy(p, "\n");
    out(msg);
    out("sdcheck: done\n");

    if (argc > 1 && strcmp(argv[1], "-r") == 0) {
        int t = _iocs_ontime().sec;
        while ((unsigned)(_iocs_ontime().sec - t) < 200)    // シリアルの送信が終わるのを待つ
            ;
        _dos_super(0);
        __asm__ volatile ("moveq.l #0,%d0\n trap #10\n");
    }
    return 0;
}
