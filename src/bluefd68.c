/*
 * bluefd68 - BlueSCSI の SD カードにある XDF を選んで起動するメニュー (本体)
 *
 * SRAM から起動し、選んだ XDF をメモリに読んで、FD が入っているものとして起動する。
 * OS の起動前に動くので、IOCS だけを使う。
 *
 * The MIT License (MIT)
 */

#include <stddef.h>
#include <x68k/iocs.h>
#include "bluefd68.h"
#include "bluefd68_ui.h"
#include "toolbox.h"

#define XDF_SIZE        (1232 * 1024)
#define MEM_1MB         0x100000
#define MEM_MAX         0xc00000
#define PATCH_AREA      0x10000         // rompatch を置く領域
#define MAX_DISKS       7               // rompatch の xdf_data に入る数 (末尾は 0)
#define ROWS            20              // 一度に表示する行数
#define LIST_X          2               // 一覧の位置と幅 (文字単位)
#define LIST_Y          5
#define LIST_W          42
#define SIDE_X          50              // 右の欄
#define SIDE_W          42
#define NAME_W          33              // 名前の幅 (フォルダの「/」を含む)
#define FIND_TIMEOUT    1500            // BlueSCSI の準備ができるまで待つ時間 (1/100秒単位)

#define BLANK_TIME      180             // 操作がないとき画面を暗くするまでの秒数
#define SEARCH_MAX      20

#define RECOVER_TIMEOUT 500             // バスリセットのあと応答を待つ時間

#define KEY_ESC         0x01
#define KEY_BS          0x0f
#define KEY_RETURN      0x1d
#define KEY_SPACE       0x35
#define KEY_ROLLUP      0x38
#define KEY_ROLLDOWN    0x39
#define KEY_UP          0x3c
#define KEY_LEFT        0x3b
#define KEY_DOWN        0x3e
#define KEY_ENTER       0x4e
#define KEY_SLASH       0x33
#define KEY_F1          0x63
#define KEY_F2          0x64
#define KEY_F5          0x67

struct drive_data {                     // rompatch.S と同じ並び
    uint32_t xdf_ptr;
    uint8_t status;
    uint8_t diskflag;
    uint8_t xdf_num;
    uint8_t reserved;
};

extern char rom_patch[], rom_patch_end[], xdf_data[], drive_data[], sd_handler[], sd_slots[], sd_id[];

int can_read(uint32_t addr);
int probe_mem(uint32_t addr);
void flush_cache(void);
void boot_patch(uint32_t patch) __attribute__((noreturn));

static struct tb_entry entry[TB_MAX_FILES + 1];   // 先頭に「..」を足すことがある
static uint8_t order[MAX_DISKS];        // 選んだ順に entry の番号を入れる
static int n_order;
static int n_files;                     // 一覧の件数 (フォルダを含む)
static int n_disks;                     // そのうち XDF の数
static int has_dirs;                    // フォルダを切り替えられる
static char cwd[TB_PATH_SIZE];          // 今見ているフォルダ
static int dir_changed;                 // 既定のフォルダから切り替えた
static int base_len;                    // 既定のフォルダの名前の長さ
static int scsi_id;
static int can_save;                    // FD への書き込みを SD カードのファイルにも書ける (ファームと設定による)
static uint32_t mem_top;                // 実際に付いているメモリの末尾
static uint8_t auto_order[MAX_DISKS];      // 自動起動する entry の番号
static int n_auto;
static int auto_boot;                   // 時間がたって自動で起動した

//////////////////////////////////////////////////////////////////////////////

void *memcpy(void *d, const void *s, size_t n)
{
    char *p = d;
    const char *q = s;
    while (n-- > 0) {
        *p++ = *q++;
    }
    return d;
}

void *memset(void *d, int c, size_t n)
{
    char *p = d;
    while (n-- > 0) {
        *p++ = c;
    }
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *p = a;
    const uint8_t *q = b;
    for (; n > 0; n--, p++, q++) {
        if (*p != *q) {
            return *p - *q;
        }
    }
    return 0;
}

static void print(const char *s)
{
    _iocs_b_print(s);
}

static void print_num(uint32_t n)
{
    char b[11];
    char *p = &b[10];
    *p = '\0';
    do {
        *--p = '0' + n % 10;
        n /= 10;
    } while (n);
    print(p);
}

static int elapsed(int start)           // 1/100秒単位
{
    int t = _iocs_ontime().sec - start;
    return t < 0 ? t + 24 * 60 * 60 * 100 : t;
}

static int key_char;                    // 最後に押したキーの文字

static int get_key(void)                // 押されていなければ 0
{
    if (!_iocs_b_keysns()) {
        return 0;
    }
    int key = _iocs_b_keyinp();
    key_char = key & 0xff;
    return (key >> 8) & 0x7f;
}

// 押しているキーを離すまで待ち、その繰り返しを捨てる (次の画面でも同じ操作をしないように)
static void wait_release(int key)
{
    while (_iocs_bitsns(key >> 3) & (1 << (key & 7)))
        ;
    while (((_iocs_b_keysns() >> 8) & 0x7f) == key) {
        _iocs_b_keyinp();
    }
}

static void flush_keys(void)
{
    for (int i = 0; i < 64 && _iocs_b_keysns(); i++) {
        _iocs_b_keyinp();
    }
}

static void set_result(int result)
{
    if (BLUEFD68_HEADER->result != result) {
        SRAM_WRITE_EN();
        BLUEFD68_HEADER->result = result;
        SRAM_WRITE_DIS();
    }
}

static void set_memsize(uint32_t orig, uint32_t size)
{
    SRAM_WRITE_EN();
    BLUEFD68_HEADER->mem_orig = orig;
    BLUEFD68_HEADER->mem_set = size;
    SRAM_MEMSIZE = size;
    SRAM_WRITE_DIS();
}

//////////////////////////////////////////////////////////////////////////////
// RS-232C からの操作。1 行ずつコマンドを受け取って返事をする (通信速度は SRAM の設定のまま)

static int ser_ok;                      // 送信できる
static int remote;                      // 最後の操作が RS-232C からだった
static int ser_active;                  // コマンドを 1 つでも受け取った
static int ser_errors;                  // ERR を返した回数

static void ser_putc(int c)
{
    if (!ser_ok) {
        return;
    }
    int start = _iocs_ontime().sec;
    while (!_iocs_osns232c()) {
        if (elapsed(start) > 100) {     // 送れなければ、次にコマンドが届くまであきらめる
            ser_ok = 0;
            return;
        }
    }
    _iocs_out232c(c);
}

static void ser_print(const char *s)
{
    while (*s) {
        ser_putc((uint8_t)*s++);
    }
}

static void ser_num(const char *s, int n)   // 0-999
{
    ser_print(s);
    if (n >= 100) {
        ser_putc('0' + n / 100);
    }
    if (n >= 10) {
        ser_putc('0' + n / 10 % 10);
    }
    ser_putc('0' + n % 10);
}

static void ser_line(const char *a, const char *b)
{
    ser_print(a);
    ser_print(b);
    ser_print("\r\n");
}

static void ser_error(const char *msg)
{
    ser_errors++;
    ser_line("ERR ", msg);
}

static void ser_begin(void)
{
    _iocs_set232c(*(volatile uint16_t *)0xed001a);
    ser_ok = 1;
}

static int same(uint32_t addr, const char *s);

static int is_command(const char *s)
{
    static const char *const names[] = { "ls", "cd", "boot", "bootset", "eject", "new", "exit" };
    for (int i = 0; i < 7; i++) {
        const char *p = s;
        const char *q = names[i];
        while (*q && (*p | 0x20) == *q) {
            p++;
            q++;
        }
        if (*q == '\0' && (*p == '\0' || *p == ' ')) {
            return 1;
        }
    }
    return 0;
}

// 1 行届いていれば返す (改行は含まない)。なければ NULL
static char *ser_read(void)
{
    static char line[80];
    static int len;
    static int cr;
    while (_iocs_isns232c()) {
        int c = _iocs_inp232c() & 0xff;
        int lf = c == '\n' && cr;       // CR+LF は 1 つの改行とみなす
        cr = c == '\r';
        if (lf) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            int n = len;
            len = 0;
            if (n >= (int)sizeof(line)) {
                n = 0;
                line[n++] = '?';            // 長すぎる行は、知らないコマンドとして扱う
            }
            line[n] = '\0';
            // 相手がエコーを返したりログイン画面を出したりしても、秒読みを止めたり、返事を繰り返したりしない
            if (ser_active ? !same((uint32_t)line, "ERR") : is_command(line)) {
                ser_active = 1;
                ser_ok = 1;
                return line;
            }
            continue;
        }
        if (len < (int)sizeof(line)) {
            line[len++] = c;
        }
    }
    return NULL;
}

//////////////////////////////////////////////////////////////////////////////

static int same(uint32_t addr, const char *s)
{
    const char *p = (const char *)addr;
    while (*s) {
        if (*p++ != *s++) {
            return 0;
        }
    }
    return 1;
}

// SCSI IOCS を組み込む (IPL ROM 1.2 までは、SCSI から起動するときにしか組み込まれない)
// 元のベクタを返す (SCSI ROM がなければ 0)
static uint32_t install_scsi_iocs(void)
{
    // 内蔵 SCSI ROM のない機種では、バスエラーになるか、目印がない
    static const uint32_t bases[] = { 0xfc0000, 0xea0020 };
    static const char *const ids[] = { "SCSIIN", "SCSIEX" };

    for (int i = 0; i < 2; i++) {
        uint32_t base = bases[i];
        if (!can_read(base + 0x24) || !same(base + 0x24, ids[i])) {
            continue;
        }
        // 先頭に ID 0 の起動の入口の番地があり、入口の 0x14 バイト前に "SCSI" の目印、
        // 0x0c バイト前に IOCS の処理先の番地がある (X68030 では入口は IPL ROM の中を指す)
        uint32_t boot = *(uint32_t *)base;
        if (boot < 0xea0020 || boot > 0xfffffe || (boot & 1) ||
            !can_read(boot - 0x14) || !same(boot - 0x14, "SCSI")) {
            continue;
        }
        uint32_t handler = *(uint32_t *)(boot - 0x0c);
        if (handler < 0xea0020 || handler > 0xfffffe || (handler & 1)) {
            continue;
        }
        uint32_t old = _iocs_b_intvcs(0x1f5, (void *)handler);
        _iocs_s_reset();
        return old;
    }
    return 0;
}

// BlueSCSI を探す。電源を入れた直後は応答しないことがあるので、しばらく繰り返す
static int find_bluescsi(int timeout)
{
    int own_id = *(volatile uint8_t *)0xed0070 & 7;
    int skip = 1 << own_id;             // 調べない ID
    int start = _iocs_ontime().sec;
    for (;;) {
        for (int id = 0; id < 8; id++) {
            if (skip & (1 << id)) {
                continue;
            }
            int r = tb_is_toolbox(id);
            if (r > 0) {
                return id;
            }
            if (r == TB_ERR_FATAL) {    // うまく話せない装置は、バスを戻して除外する
                _iocs_s_reset();
                skip |= 1 << id;
            }
            if (get_key() == KEY_ESC) {
                return -1;
            }
        }
        if (elapsed(start) > timeout) {
            return -1;
        }
    }
}

// 転送に失敗したあと、バスをリセットして、また応答するようになるまで待つ
static void recover(void)
{
    _iocs_s_reset();
    int start = _iocs_ontime().sec;
    while (tb_is_toolbox(scsi_id) <= 0 && elapsed(start) < RECOVER_TIMEOUT)
        ;
}

static int compare(const char *a, const char *b)
{
    for (;; a++, b++) {
        int ca = *(const uint8_t *)a;
        int cb = *(const uint8_t *)b;
        if (ca >= 'a' && ca <= 'z') ca -= 0x20;
        if (cb >= 'a' && cb <= 'z') cb -= 0x20;
        if (ca != cb || ca == 0) {
            return ca - cb;
        }
    }
}

static int length(const char *s)
{
    int n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

// フォルダを先に、それぞれ名前の順に並べる
static int entry_order(const struct tb_entry *a, const struct tb_entry *b)
{
    return a->is_file != b->is_file ? a->is_file - b->is_file : compare(a->name, b->name);
}

// 一覧を読み、XDF とフォルダだけを並べる
static int read_list(void)
{
    int count = tb_count(scsi_id);
    int parent = has_dirs && cwd[base_len] != '\0';     // 上のフォルダに戻る行を先頭に置く
    n_files = 0;
    n_disks = 0;
    if (count < 0 || tb_list(scsi_id, entry + parent, count) != 0) {
        return -1;
    }
    if (parent) {
        memset(&entry[0], 0, sizeof(entry[0]));
        entry[0].name[0] = entry[0].name[1] = '.';
        n_files = 1;
    }
    for (int i = parent; i < count + parent; i++) {
        if (entry[i].is_file ? tb_size(&entry[i]) != XDF_SIZE : !has_dirs) {
            continue;
        }
        struct tb_entry e = entry[i];
        e.is_file = e.is_file != 0;
        n_disks += e.is_file;
        e.name[32] = '\0';
        int j;
        for (j = n_files; j > parent && entry_order(&entry[j - 1], &e) > 0; j--) {
            entry[j] = entry[j - 1];
        }
        entry[j] = e;
        n_files++;
    }
    return n_files;
}

// 既定のフォルダに戻して、フォルダを切り替えられるか調べる
static int init_dir(void)
{
    has_dirs = tb_has_dirs(scsi_id);
    if (has_dirs <= 0) {
        return has_dirs;
    }
    if (tb_set_dir(scsi_id, "") != 0 || tb_get_dir(scsi_id, cwd) != 0) {
        has_dirs = 0;
        return -1;
    }
    base_len = length(cwd);
    return 0;
}

// BlueSCSI の設定を元に戻す (電源を切るまで残り、ほかの Toolbox のプログラムに影響するため)
static void reset_dir(void)
{
    if (dir_changed && tb_set_dir(scsi_id, "") != 0) {
        recover();
        if (tb_set_dir(scsi_id, "") < 0) {
            _iocs_s_reset();
        }
    }
    dir_changed = 0;
}

static void show_message(const char *msg, int wait);

// entry[i] のフォルダに移る。戻り値はカーソルの位置 (負: 元のフォルダも読めない)
static int change_dir(int i)
{
    char old[TB_PATH_SIZE];
    char from[TB_PATH_SIZE];
    int len = length(cwd);
    const char *msg = "can't read the folder (max 100 items)";

    memcpy(old, cwd, sizeof(old));
    from[0] = '\0';
    if (entry[i].name[0] == '.' && entry[i].name[1] == '.' && entry[i].name[2] == '\0') {
        while (len > base_len && cwd[len] != '/') {
            len--;
        }
        memcpy(from, cwd + len + 1, sizeof(cwd) - len - 1);
        cwd[len] = '\0';
    } else {
        int n = length(entry[i].name);
        memcpy(from, entry[i].name, n + 1);
        // 32 バイトなら、続きが切れているかもしれない。ないフォルダを指定すると、BlueSCSI が作ってしまう
        if (n >= 32 || len + 1 + n + 1 > TB_PATH_SIZE) {
            msg = "folder name is too long";
            goto fail;
        }
        cwd[len] = '/';
        memcpy(cwd + len + 1, entry[i].name, n + 1);
        from[0] = '\0';
    }
    dir_changed = 1;
    for (int retry = 0; retry < 2; retry++) {
        if (tb_set_dir(scsi_id, cwd) == 0 && read_list() >= 0) {
            for (int j = 0; j < n_files; j++) {         // 戻ったときは、出てきたフォルダに合わせる
                if (!entry[j].is_file && compare(entry[j].name, from) == 0) {
                    return j;
                }
            }
            return 0;
        }
        recover();
    }
fail:
    show_message(msg, 1);
    memcpy(cwd, old, sizeof(cwd));
    if (tb_set_dir(scsi_id, cwd) != 0 || read_list() < 0) {
        return -1;
    }
    return i < n_files ? i : 0;
}

//////////////////////////////////////////////////////////////////////////////

static int upper(char c)
{
    return c >= 'a' && c <= 'z' ? c - 0x20 : (uint8_t)c;
}

// 名前の中の、何枚目かを表す文字の位置を返す。なければ -1
// 「_1」「-1」「_A」「-A」「Disk 1」「DiskA」の形だけを見る (続編の「GAME2」などを組にしないため)
static int disk_mark(const char *name)
{
    int len = 0;
    while (name[len] != '\0') {
        len++;
    }
    for (int i = len - 1; i > 0; i--) {
        int c = upper(name[i]);
        int next = upper(name[i + 1]);
        if (!((c >= '1' && c <= '9') || (c >= 'A' && c <= 'I')) ||
            (next >= '0' && next <= '9') || (next >= 'A' && next <= 'Z')) {
            continue;
        }
        if (name[i - 1] == '_' || name[i - 1] == '-') {
            return i;
        }
        int j = name[i - 1] == ' ' ? i - 1 : i;
        if (j >= 4 && upper(name[j - 4]) == 'D' && upper(name[j - 3]) == 'I' && upper(name[j - 2]) == 'S' &&
            (upper(name[j - 1]) == 'K' || upper(name[j - 1]) == 'C')) {
            return i;
        }
    }
    return -1;
}

// first が組の 1 枚目なら、2 枚目以降も続けて set に入れる。枚数を返す
static int disk_set(int first, uint8_t *set)
{
    char name[sizeof(entry[0].name) + 1];
    int n = 0;
    set[n++] = first;
    memcpy(name, entry[first].name, sizeof(entry[0].name));
    name[sizeof(name) - 1] = '\0';
    int mark = disk_mark(name);
    if (mark < 0 || (name[mark] != '1' && upper(name[mark]) != 'A')) {
        return n;
    }
    while (n < MAX_DISKS && PATCH_AREA + (n + 1) * XDF_SIZE + MEM_1MB <= mem_top) {
        int i;
        name[mark]++;
        for (i = 0; i < n_files && (!entry[i].is_file || compare(entry[i].name, name) != 0); i++)
            ;
        if (i == n_files) {
            break;
        }
        set[n++] = i;
    }
    return n;
}

// 自動起動の設定を読む。見つからない XDF があれば自動起動しない
static void read_auto(void)
{
    char name[BLUEFD68_AUTO_MAX][34];
    n_auto = 0;
    memcpy(name, (const void *)BLUEFD68_HEADER->auto_name, sizeof(name));
    if (BLUEFD68_HEADER->auto_once) {     // 起動に失敗しても繰り返さないように、先に消す
        SRAM_WRITE_EN();
        for (int i = 0; i < BLUEFD68_AUTO_MAX; i++) {
            BLUEFD68_HEADER->auto_name[i][0] = '\0';
        }
        BLUEFD68_HEADER->auto_once = 0;
        SRAM_WRITE_DIS();
    }
    for (int i = 0; i < BLUEFD68_AUTO_MAX && name[i][0] != '\0'; i++) {
        int j;
        name[i][33] = '\0';
        for (j = 0; j < n_files && (!entry[j].is_file || compare(entry[j].name, name[i]) != 0); j++)
            ;
        if (j == n_files) {
            n_auto = 0;
            set_result(BLUEFD68_R_AUTO_NOT_FOUND);
            return;
        }
        auto_order[n_auto++] = j;
    }
    if (n_auto == 1) {
        n_auto = disk_set(auto_order[0], auto_order);
    }
}

// 色を付けて表示する
static void put(int x, int y, int color, const char *s)
{
    _iocs_b_locate(x, y);
    _iocs_b_color(color);
    print(s);
}

static int is_lead(uint8_t c)           // 2 バイト文字の 1 バイト目か
{
    return (c >= 0x81 && c <= 0x9f) || c >= 0xe0;
}

// w 文字 (TB_PATH_SIZE まで) に揃えて表示する。表示できない文字は ? にする
static void print_name(const char *s, int slash, int w)
{
    char b[TB_PATH_SIZE + 1];
    int n = 0;
    if (w > TB_PATH_SIZE) {
        w = TB_PATH_SIZE;
    }
    for (; *s && n < w; s++) {
        if (is_lead(*s)) {                  // 半分だけになる文字は表示しない
            if (n + 1 == w || s[1] == '\0') {
                break;
            }
            b[n++] = *s++;
        }
        b[n++] = (uint8_t)*s >= 0x20 && *s != 0x7f ? *s : '?';
    }
    if (slash && n < w) {
        b[n++] = '/';
    }
    while (n < w) {
        b[n++] = ' ';
    }
    b[n] = '\0';
    print(b);
}

static void draw_row(int i, int top)
{
    char b[] = "[ ] ";
    for (int j = 0; j < n_order; j++) {
        if (order[j] == i) {
            b[1] = '0' + j;                 // 0, 1 はドライブの番号。入れ替えキーの数字とも同じ
        }
    }
    int used = i < n_files;
    int file = used && entry[i].is_file;
    put(LIST_X + 2, LIST_Y + i - top, b[1] == ' ' ? UI_SUB : UI_MARK, file ? b : "    ");
    _iocs_b_color(file ? UI_TEXT : UI_MARK);
    print_name(used ? entry[i].name : "", used && !file, NAME_W);
}

static void draw_cursor(int row, int on)
{
    ui_fill(LIST_X - 1, LIST_W, (LIST_Y + row) * 16, 16, on ? UI_CURSOR : UI_PANEL);
    put(LIST_X, LIST_Y + row, UI_TEXT, on ? ">" : " ");
}

static void draw_bar(int top)
{
    if (n_files > ROWS) {
        int h = ROWS * 16;
        int len = h * ROWS / n_files;
        int y = (h - len) * top / (n_files - ROWS);
        ui_fill(LIST_X + LIST_W, 1, LIST_Y * 16, y, UI_BAR);
        ui_fill(LIST_X + LIST_W, 1, LIST_Y * 16 + y, len, UI_CURSOR);
        ui_fill(LIST_X + LIST_W, 1, LIST_Y * 16 + y + len, h - y - len, UI_BAR);
    }
}

// 右の欄: 選んだディスクとメモリの使い方
static void draw_side(void)
{
    for (int i = 0; i < MAX_DISKS; i++) {
        char b[] = "0: ";
        b[0] += i;
        put(SIDE_X, LIST_Y + 1 + i + (i >= 2 ? 2 : 0), i < n_order ? UI_MARK : UI_SUB, b);
        _iocs_b_color(i < n_order ? UI_TEXT : UI_SUB);
        print_name(i < n_order ? entry[order[i]].name : "-", 0, SIDE_W - 4);
    }
    int total = mem_top / MEM_1MB;
    int left = total;
    if (n_order > 0) {
        left = (int)(mem_top - PATCH_AREA - n_order * XDF_SIZE) / MEM_1MB;
        if (left < 0) {
            left = 0;
        }
    }
    for (int i = 0; i < total; i++) {       // 1MB を 1 つの箱で表す
        ui_fill(SIDE_X + i * 3, 2, (LIST_Y + 13) * 16 + 2, 12, i < left ? UI_CURSOR : UI_BAR);
    }
    put(SIDE_X, LIST_Y + 14, UI_TEXT, "");
    print_num(left);
    print(" MB free");
    if (n_order > 0) {
        print(", ");
        print_num(total - left);
        print(" MB for disks");
    }
    print_name("", 0, 14);
}

// 本体の FD ドライブにディスクが入っているか
static int real_disk(int drive)
{
    return (_iocs_b_drvchk(0x9070 | drive << 8, 9) & 2) != 0;
}

static int real_drawn;                  // 描いた状態 (bit0:ドライブ0 bit1:ドライブ1、-1:描いていない)

static void draw_real(void)
{
    int now = real_disk(0) | real_disk(1) << 1;
    if (now == real_drawn) {
        return;
    }
    real_drawn = now;
    for (int i = 0; i < 2; i++) {
        char b[] = "0: ";
        b[0] += i;
        put(SIDE_X + i * 14, LIST_Y + 11, now >> i & 1 ? UI_MARK : UI_SUB, b);
        put(SIDE_X + i * 14 + 3, LIST_Y + 11, now >> i & 1 ? UI_TEXT : UI_SUB, now >> i & 1 ? "disk in " : "no disk ");
    }
}

// 本体の FD ドライブからディスクを出す。できなければ理由を返す
static const char *eject_real(int drive)
{
    if (!real_disk(drive)) {
        return drive ? "no disk in the real drive 1" : "no disk in the real drive 0";
    }
    _iocs_b_eject(0x9070 | drive << 8);
    struct iocs_time t = _iocs_ontime();
    while (real_disk(drive)) {
        if (elapsed(t.sec) >= 200) {
            return "the disk did not come out";
        }
    }
    return NULL;
}

static void draw(int cur, int top)
{
    ui_fill(LIST_X - 1, LIST_W, LIST_Y * 16, ROWS * 16, UI_PANEL);      // 前のカーソルを消す
    for (int row = 0; row < ROWS; row++) {
        put(LIST_X, LIST_Y + row, UI_TEXT, " ");
        draw_row(top + row, top);
    }
    draw_bar(top);
    draw_side();
    draw_cursor(cur - top, 1);
}

static void help(const char *key, const char *text)
{
    _iocs_b_color(UI_MARK);
    print(key);
    _iocs_b_color(UI_TEXT);
    print(" ");
    print(text);
    print("   ");
}

static void draw_title(void)
{
    ui_clear();
    ui_fill(0, 96, 0, 46, UI_BAR);
    ui_fill(0, 96, 46, 2, UI_CURSOR);
    ui_icon(2, 7);
    ui_title(8, 7, "BlueFD68");
    put(26, 1, UI_SUB, "FD boot menu for BlueSCSI");
    put(76, 1, UI_SUB, "SCSI ID ");
    _iocs_b_color(UI_TEXT);
    print_num(scsi_id);

    put(LIST_X, 3, UI_MARK, "SD:");
    print_name(cwd + base_len, 1, length(cwd + base_len) + 1);
    _iocs_b_color(UI_SUB);
    print("  (");
    int dirs = n_files - n_disks - (cwd[base_len] != '\0');    // 「..」は数えない
    if (dirs > 0) {
        print_num(dirs);
        print(" folders, ");
    }
    print_num(n_disks);
    print(" disks)");

    ui_fill(LIST_X - 1, LIST_W + 2, LIST_Y * 16 - 6, ROWS * 16 + 12, UI_PANEL);
    ui_fill(LIST_X - 1, LIST_W + 2, LIST_Y * 16 - 8, 2, UI_CURSOR);
    ui_fill(SIDE_X - 2, SIDE_W + 4, LIST_Y * 16 - 6, ROWS * 16 + 12, UI_PANEL);
    ui_fill(SIDE_X - 2, SIDE_W + 4, LIST_Y * 16 - 8, 2, UI_CURSOR);
    put(SIDE_X, LIST_Y, UI_SUB, "FLOPPY DRIVES");
    if (can_save) {
        put(SIDE_X + 16, LIST_Y, UI_MARK, "writes go to the SD card");
    }
    put(SIDE_X, LIST_Y + 4, UI_SUB, "WAITING");
    put(SIDE_X, LIST_Y + 10, UI_SUB, "REAL FD DRIVES (F1/F2: eject)");
    real_drawn = -1;
    draw_real();
    put(SIDE_X, LIST_Y + 12, UI_SUB, "MEMORY");
    put(SIDE_X, LIST_Y + 16, UI_SUB, "SWAP DISKS AFTER BOOT");
    _iocs_b_locate(SIDE_X, LIST_Y + 17);
    help("OPT.2 + 0-6", "swap drive 0");
    _iocs_b_locate(SIDE_X, LIST_Y + 18);
    help("SHIFT + OPT.2 + 0-6", "swap drive 1");

    ui_fill(0, 96, 26 * 16 - 6, 2, UI_CURSOR);
    ui_fill(0, 96, 26 * 16 - 4, 40, UI_BAR);
    _iocs_b_locate(LIST_X, 26);
    help("Up/Down", "move");
    help("A-Z/0-9", "jump");
    help("/", "search");
    help("Space", "select disks");
    help("Return", has_dirs ? "boot / open" : "boot");
    _iocs_b_locate(LIST_X, 27);
    if (has_dirs) {
        help("Left/BS", "parent folder");
    }
    help("ESC", "normal boot");
    help("F1/F2", "eject real FD");
    if (can_save) {
        help("F5", "new blank disk");
    }
}

// 中央の枠
static void draw_box(void)
{
    for (int y = 12; y < 18; y++) {
        put(20, y, UI_TEXT, "");
        print_name("", 0, 56);
    }
    ui_fill(20, 56, 12 * 16, 6 * 16, UI_BAR);
    ui_fill(20, 56, 12 * 16, 2, UI_CURSOR);
    ui_fill(20, 56, 18 * 16 - 2, 2, UI_CURSOR);
}

static void show_message(const char *msg, int wait)
{
    ser_error(msg);
    draw_box();
    put(23, 14, UI_MARK, msg);
    if (wait && !remote) {
        put(23, 15, UI_TEXT, "press any key");
        flush_keys();
        _iocs_b_keyinp();
    }
}

// フォーマット済みの空のディスクの中身を、name に書く。できたら 1
static int write_blank(const char *name, int dma)
{
    static uint8_t block[8192];
    static const char boot[] =          // 起動すると、文字を出して止まる
        "\x60\x3c\x90" "BLUEFD68"
        "\0\x04\x01\x01\0\x02\xc0\0\xd0\x04\xfe\x02\0\x08\0\x02\0"      // 1232KB の BPB
        "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0" "           " "FAT12   "
        "\x43\xfa\0\x08"               // lea 文字列(pc),a1
        "\x70\x21\x4e\x4f"             // _B_PRINT
        "\x60\xfe"                      // bra *
        "\x1aThis disk has no system.";
    _Static_assert(sizeof(boot) == 0x48 + 26, "boot");

    ui_fill(23, 50, 16 * 16, 12, UI_BACK);
    if (tb_create(scsi_id, name) != 0) {
        return 0;
    }
    memset(block, 0, sizeof(block));
    memcpy(block, boot, sizeof(boot));
    for (int i = 1; i <= 3; i += 2) {       // FAT は 2 セクタずつ 2 個
        block[i * 1024] = 0xfe;
        block[i * 1024 + 1] = block[i * 1024 + 2] = 0xff;
    }
    for (uint32_t pos = 0; pos < XDF_SIZE; pos += sizeof(block)) {
        if (pos == sizeof(block)) {
            memset(block, 0, sizeof(block));
        }
        if (tb_append(scsi_id, block, sizeof(block), dma) != 0) {
            tb_create_end(scsi_id);
            return 0;
        }
        ui_fill(23, 50 * (pos / sizeof(block) + 1) / (XDF_SIZE / sizeof(block)), 16 * 16, 12, UI_CURSOR);
    }
    return tb_create_end(scsi_id) == 0;
}

// フォーマット済みの空のディスクを作り、カーソルの位置を cur に入れる。できなければ理由を返す
// ask なら、作る前に確かめる (やめたときは "" を返す)
static const char *new_disk(int *cur, int ask)
{
    char name[] = "BLANK01.XDF";
    const char *msg = "can't read the folder";
    int n = 0;

    if (!can_save) {
        return "needs a firmware that saves to the SD card";
    }
    // 名前を調べるので、XDF 以外も含めて読み直す。100 個を超えると、フォルダを開けなくなる
    int count = tb_count(scsi_id);
    if (count < 0 || tb_list(scsi_id, entry, count) != 0) {
        recover();
        goto end;
    }
    if (count >= TB_MAX_FILES) {
        msg = "too many files in this folder (max 100)";
        goto end;
    }
    for (n = 1; n < 100; n++) {
        int i;
        name[5] = '0' + n / 10;
        name[6] = '0' + n % 10;
        for (i = 0; i < count; i++) {
            entry[i].name[32] = '\0';
            if (compare(entry[i].name, name) == 0) {
                break;
            }
        }
        if (i == count) {
            break;
        }
    }
    if (n == 100) {
        msg = "too many blank disks";
        n = 0;
        goto end;
    }
    draw_box();
    if (ask) {
        put(23, 13, UI_TEXT, "create a blank disk here?");
        put(23, 14, UI_MARK, name);
        _iocs_b_locate(23, 16);
        help("Return", "create");
        help("ESC", "cancel");
        flush_keys();
        int key;
        do {
            key = get_key();
        } while (key != KEY_RETURN && key != KEY_ENTER && key != KEY_ESC);
        wait_release(key);
        if (key == KEY_ESC) {
            msg = "";
            n = 0;
            goto end;
        }
        draw_box();
    }
    put(23, 13, UI_SUB, "creating");
    put(23, 14, UI_TEXT, name);
    if (!write_blank(name, 1)) {            // DMA で失敗したらプログラム転送でやり直す
        recover();
        if (!write_blank(name, 0)) {
            recover();
            n = 0;                          // 途中までのファイルが残ることがある (大きさが違うので、一覧には出ない)
            static char failed[] = "failed, delete BLANK00.XDF on the SD card";
            memcpy(failed + 15, name, sizeof(name) - 1);
            msg = failed;
        }
    }
end:
    if (read_list() < 0) {
        recover();
        if (read_list() < 0) {
            n_files = 0;
            return "can't read the folder";
        }
    }
    if (*cur >= n_files) {
        *cur = 0;
    }
    if (n == 0) {
        return msg;
    }
    for (int i = 0; i < n_files; i++) {
        if (entry[i].is_file && compare(entry[i].name, name) == 0) {
            *cur = i;
            return NULL;
        }
    }
    return msg;
}

static int alnum(int c)                 // 英大文字か数字にする。それ以外は 0
{
    c = upper(c);
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? c : 0;
}

// name が s で始まるか。空白や記号は無視する
static int starts_with(const char *name, const char *s)
{
    for (; *s && *name; name++) {
        uint8_t c = *name;
        if (is_lead(c) && name[1]) {
            name++;
        } else if (alnum(c)) {
            if (alnum(c) != *s++) {
                return 0;
            }
        }
    }
    return *s == '\0';
}

// s で始まる名前が入っていそうなフォルダか (「S」、「0-9」、「S2 Spa-Syr」の形)
static int covers(const char *name, const char *s)
{
    if (alnum(name[0]) && name[1] == '\0') {
        return alnum(name[0]) == s[0];
    }
    if (alnum(name[0]) >= 'A' && name[1] >= '0' && name[1] <= '9' && name[2] == ' ') {
        name += 3;
    } else if (memcmp(name, "0-9", 4) != 0) {
        return 0;
    }
    const char *to = NULL;
    for (const char *p = name; *p; p++) {
        if (*p == '-') {
            to = p + 1;
        }
    }
    if (to == NULL) {
        return 0;
    }
    int c;
    for (int i = 0; s[i] && (c = alnum(name[i])) != 0; i++) {
        if (s[i] != c) {
            if (s[i] < c) {
                return 0;
            }
            break;
        }
    }
    for (int i = 0; s[i] && (c = alnum(to[i])) != 0; i++) {
        if (s[i] != c) {
            return s[i] < c;
        }
    }
    return 1;
}

enum { MATCH_HEAD, MATCH_FOLDER, MATCH_PART, MATCH_KINDS };

// i 番目の項目が s に合うか。名前の先頭、範囲の名前のフォルダ、名前の途中のどれで合うかを kind で選ぶ
static int match(int i, const char *s, int kind)
{
    char name[sizeof(entry[i].name)];
    memcpy(name, entry[i].name, sizeof(name));
    if (entry[i].is_file) {                 // 拡張子は探さない
        char *dot = NULL;
        for (char *p = name; *p; p++) {
            if (*p == '.') {
                dot = p;
            }
        }
        if (dot) {
            *dot = '\0';
        }
    }
    switch (kind) {
    case MATCH_HEAD:
        return starts_with(name, s);
    case MATCH_FOLDER:
        return !entry[i].is_file && covers(name, s);
    default:
        for (const char *p = name; *p; p++) {
            if (starts_with(p, s)) {
                return 1;
            }
            if (is_lead(*p) && p[1]) {
                p++;
            }
        }
        return 0;
    }
}

// 先頭から探す。名前の先頭が合うものを優先する。なければ -1
static int find_first(const char *s)
{
    for (int kind = 0; kind < MATCH_KINDS; kind++) {
        for (int i = 0; i < n_files; i++) {
            if (match(i, s, kind)) {
                return i;
            }
        }
    }
    return -1;
}

// cur の次 (step が -1 なら前) に合うもの。端まで行ったら反対側から探す
static int find_next(int cur, const char *s, int step)
{
    int i = cur;
    do {
        i += step;
        i = i < 0 ? n_files - 1 : i >= n_files ? 0 : i;
        for (int kind = 0; kind < MATCH_KINDS; kind++) {
            if (match(i, s, kind)) {
                return i;
            }
        }
    } while (i != cur);
    return cur;
}

static void draw_search(const char *s)      // NULL なら消す
{
    put(LIST_X, 30, UI_SUB, s ? "find: " : "");
    if (s == NULL) {
        for (int i = 0; i < 3; i++) {
            print_name("", 0, 30);
        }
        return;
    }
    _iocs_b_color(UI_MARK);
    print(s);
    print("_");
    print_name("", 0, SEARCH_MAX + 2 - length(s));
    help("Up/Down", "next");
    help("Return", "OK");
    help("ESC", "cancel");
}

static void ser_ready(int timeout)
{
    ser_num("BlueFD68 READY timeout=", timeout);
    ser_num(" mem=", mem_top / MEM_1MB);
    ser_num(" items=", n_files);
    ser_line("", "");
}

// 10 進数を読んで進める。数字だけでなければ -1
static int number(char **p)
{
    char *s = *p;
    int n = 0;
    if (*s < '0' || *s > '9') {
        return -1;
    }
    for (; *s >= '0' && *s <= '9'; s++) {
        n = n < 1000 ? n * 10 + *s - '0' : n;
    }
    if (*s != ' ' && *s != '\0') {
        return -1;
    }
    while (*s == ' ') {
        s++;
    }
    *p = s;
    return n;
}

enum { CMD_DONE, CMD_MOVED, CMD_BOOT, CMD_EXIT };

// RS-232C のコマンドを実行する。CMD_BOOT なら order に入れたディスクで起動する
static int command(char *p, int *cur)
{
    while (*p == ' ') {
        p++;
    }
    char *name = p;
    while (*p != '\0' && *p != ' ') {
        p++;
    }
    while (*p == ' ') {
        *p++ = '\0';
    }
    if (*name == '\0') {
        ser_ready(0);
        return CMD_DONE;
    }
    if (compare(name, "ls") == 0) {
        ser_line("DIR /", cwd[base_len] ? cwd + base_len + 1 : "");
        for (int i = 0; i < n_files; i++) {
            ser_num("", i);
            ser_line(entry[i].is_file ? " F " : " D ", entry[i].name);
        }
        ser_num("OK ", n_files);
        ser_line("", "");
        return CMD_DONE;
    }
    if (compare(name, "cd") == 0) {
        char *q = p;
        int i = number(&q);
        if (i < 0 || *q != '\0' || i >= n_files || entry[i].is_file) {     // 番号でなければ、名前で探す
            for (i = 0; i < n_files && (entry[i].is_file || compare(entry[i].name, p) != 0); i++)
                ;
        }
        if (i >= n_files || entry[i].is_file) {
            ser_error("no such folder");
            return CMD_DONE;
        }
        int errors = ser_errors;
        n_order = 0;
        *cur = change_dir(i);
        if (*cur < 0) {
            return CMD_EXIT;
        }
        if (ser_errors == errors) {
            ser_line("OK /", cwd[base_len] ? cwd + base_len + 1 : "");
        }
        return CMD_MOVED;
    }
    int set = compare(name, "bootset") == 0;
    if (set || compare(name, "boot") == 0) {
        uint8_t list[MAX_DISKS];
        int n = 0;
        do {
            int i = number(&p);
            for (int j = 0; j < n; j++) {
                if (list[j] == i) {
                    i = -1;
                }
            }
            if (i < 0 || i >= n_files || !entry[i].is_file || n >= (set ? 1 : MAX_DISKS)) {
                ser_error("bad disk number");
                return CMD_DONE;
            }
            list[n++] = i;
        } while (*p != '\0');
        n_order = n;
        memcpy(order, list, n);
        if (set) {
            n_order = disk_set(list[0], order);
        }
        return CMD_BOOT;
    }
    if (compare(name, "eject") == 0) {
        int i = number(&p);
        const char *msg = i < 0 || i > 1 || *p != '\0' ? "usage: eject 0 | eject 1" : eject_real(i);
        if (msg) {
            ser_error(msg);
        } else {
            ser_line("OK", "");
        }
        return CMD_DONE;
    }
    if (compare(name, "new") == 0) {
        const char *msg = *p != '\0' ? "usage: new" : new_disk(cur, 0);
        n_order = 0;                        // 番号が変わる
        if (msg) {
            ser_error(msg);
        } else {
            ser_num("OK ", *cur);
            ser_line(" ", entry[*cur].name);
        }
        return n_files > 0 ? CMD_MOVED : CMD_EXIT;
    }
    if (compare(name, "exit") == 0) {
        return CMD_EXIT;
    }
    ser_error("commands: ls | cd N|NAME | boot N [N..] | bootset N | eject 0/1 | new | exit");
    return CMD_DONE;
}

// 起動するディスクを選ぶ。0 なら通常の起動
static int select_disks(void)
{
    int cur = 0;
    int top = 0;
    int timeout = BLUEFD68_HEADER->timeout;
    int start = _iocs_ontime().sec;
    int shown = -1;

    if (n_auto > 0) {
        cur = auto_order[0];
        if (timeout == 0) {
            timeout = 10;
        }
    }

    int drawn_cur = 0;
    int drawn_top = -1;                     // 一覧を描いたときの先頭 (-1:描き直す)
    char search[SEARCH_MAX + 1];            // 打った文字
    int n_search = 0;
    int searching = 0;                      // 検索モード
    int search_from = 0;                    // 検索を始めた位置

    if (remote) {                           // RS-232C からの起動に失敗して戻ったときは、次のコマンドを待つ
        timeout = 0;
    }
    draw_title();
    n_order = 0;
    flush_keys();
    ser_ready(timeout);
    for (;;) {
        if (cur < top) {
            top = cur;
        } else if (cur >= top + ROWS) {
            top = cur - ROWS + 1;
        }
        if (!_iocs_b_keysns()) {            // キーがたまっていれば、全部処理してから描く
            int up = top - drawn_top;
            if (drawn_top < 0) {
                draw(cur, top);
            } else if (top != drawn_top) {
                draw_cursor(drawn_cur - drawn_top, 0);
                if (up == 1 || up == -1) {  // 1 行だけなら、画面をずらして新しい行だけを描く
                    ui_scroll(LIST_X + 2, NAME_W + 7, LIST_Y * 16, ROWS * 16, up > 0);
                    draw_row(up > 0 ? top + ROWS - 1 : top, top);
                } else {
                    for (int row = 0; row < ROWS; row++) {
                        draw_row(top + row, top);
                    }
                }
                draw_bar(top);
                draw_cursor(cur - top, 1);
            } else if (cur != drawn_cur) {  // カーソルだけを動かす
                draw_cursor(drawn_cur - top, 0);
                draw_cursor(cur - top, 1);
            }
            drawn_cur = cur;
            drawn_top = top;
        }
        int key;
        char *line = NULL;
        int contrast = -1;                  // 暗くする前の明るさ (-1:暗くしていない)
        int idle = _iocs_ontime().sec;
        int polled = idle;
        while ((key = get_key()) == 0 && (line = ser_read()) == NULL) {
            if (elapsed(polled) >= 50) {    // 本体のドライブの出し入れを画面に出す
                polled = _iocs_ontime().sec;
                draw_real();
            }
            if (contrast < 0 && elapsed(idle) >= BLANK_TIME * 100) {
                contrast = _iocs_contrast(-1) & 15;
                _iocs_contrast(0);
            }
            if (timeout) {
                int left = timeout - elapsed(start) / 100;
                if (left <= 0) {
                    for (n_order = 0; n_order < n_auto; n_order++) {
                        order[n_order] = auto_order[n_order];
                    }
                    auto_boot = 1;
                    return n_order;
                }
                if (left != shown) {
                    shown = left;
                    put(LIST_X, 30, UI_MARK, n_auto > 0 ? "auto boot in " : "normal boot in ");
                    print_num(left);
                    print(" s ");
                    ui_fill(LIST_X, 92, 29 * 16 + 4, 4, UI_PANEL);
                    ui_fill(LIST_X, 92 * left / timeout, 29 * 16 + 4, 4, UI_CURSOR);
                }
            }
        }
        if (contrast >= 0) {
            _iocs_contrast(contrast);
            if (key) {                      // 画面を戻すだけで、キーの働きはしない
                wait_release(key);
                continue;
            }
        }
        if (timeout) {
            timeout = 0;
            put(LIST_X, 30, UI_TEXT, "");
            print_name("", 0, 22);
            ui_fill(LIST_X, 92, 29 * 16 + 4, 4, UI_BACK);
        }
        remote = key == 0;
        if (remote) {
            switch (command(line, &cur)) {
            case CMD_BOOT:
                return n_order;
            case CMD_EXIT:
                return 0;
            case CMD_MOVED:
                top = 0;
                searching = 0;
                n_search = 0;
                draw_title();
                draw_search(NULL);
                drawn_top = -1;
            }
            continue;
        }
        if (searching) {
            int c = alnum(key_char);
            if (key == KEY_RETURN || key == KEY_ENTER || key == KEY_ESC || (key == KEY_BS && n_search == 0)) {
                if (key == KEY_ESC) {
                    cur = search_from;
                    n_search = 0;
                }
                searching = 0;
                draw_search(NULL);
                wait_release(key);          // 続けて起動したり、通常の起動に進んだりしないように
            } else if (key == KEY_UP || key == KEY_DOWN) {
                if (n_search > 0) {
                    cur = find_next(cur, search, key == KEY_UP ? -1 : 1);
                }
            } else if (key == KEY_BS) {
                search[--n_search] = '\0';
                cur = n_search > 0 ? find_first(search) : search_from;
                draw_search(search);
            } else if (c != 0 && n_search < SEARCH_MAX) {
                search[n_search] = c;
                search[n_search + 1] = '\0';
                int found = find_first(search);
                if (found >= 0) {
                    cur = found;
                    n_search++;
                }
                search[n_search] = '\0';    // 見つからない文字は足さない
                draw_search(search);
            }
            continue;
        }
        if (key_char == '/' || key == KEY_SLASH) {
            searching = 1;
            search_from = cur;
            n_search = 0;
            search[0] = '\0';
            draw_search(search);
            continue;
        }
        if (key != KEY_RETURN && key != KEY_ENTER) {
            n_search = 0;                   // 検索した文字は、続けてフォルダを開くときだけ使う
        }
        switch (key) {
        case KEY_UP:
            cur = cur > 0 ? cur - 1 : n_files - 1;
            break;
        case KEY_DOWN:
            cur = cur < n_files - 1 ? cur + 1 : 0;
            break;
        case KEY_ROLLUP:
            cur = cur + ROWS < n_files ? cur + ROWS : n_files - 1;
            break;
        case KEY_ROLLDOWN:
            cur = cur > ROWS ? cur - ROWS : 0;
            break;
        case KEY_LEFT:
        case KEY_BS:
            if (!has_dirs || cwd[base_len] == '\0') {
                break;
            }
            cur = 0;                        // 先頭の「..」を開く
            goto open_dir;
        case KEY_SPACE: {
            int j;
            if (!entry[cur].is_file) {
                break;
            }
            for (j = 0; j < n_order && order[j] != cur; j++)
                ;
            uint8_t set[MAX_DISKS];
            int n = disk_set(cur, set);
            if (j == 0 && n_order == n && n > 1 && memcmp(order, set, n) == 0) {
                n_order = 0;                // 1 枚目を取り消したら、組ごと取り消す
            } else if (n_order == 0) {      // 1 枚目を選んだら、組ごと選ぶ
                n_order = disk_set(cur, order);
            } else if (j < n_order) {       // 選択を取り消して詰める
                for (n_order--; j < n_order; j++) {
                    order[j] = order[j + 1];
                }
            } else if (n_order < MAX_DISKS) {
                order[n_order++] = cur;
            }
            drawn_top = -1;
            break;
        }
        case KEY_RETURN:
        case KEY_ENTER:
            if (!entry[cur].is_file) {
            open_dir:
                n_order = 0;                // 選択はフォルダの中だけで有効
                if (n_search > 0 && starts_with(entry[cur].name, search)) {
                    n_search = 0;           // このフォルダ自体を探していた
                }
                int old_len = length(cwd);
                cur = change_dir(cur);
                if (cur < 0) {
                    return 0;
                }
                if (n_search > 0 && length(cwd) > old_len) {    // 開いたフォルダの中で、続きを探す
                    int i = find_first(search);
                    cur = i < 0 ? cur : i;
                }
                n_search = 0;
                top = 0;
                draw_title();
                drawn_top = -1;
                wait_release(key);
                break;
            }
            if (n_order == 0) {
                n_order = disk_set(cur, order);
            }
            return n_order;
        case KEY_F1:
        case KEY_F2: {
            const char *msg = eject_real(key - KEY_F1);
            if (msg) {
                show_message(msg, 1);
                draw_title();
                drawn_top = -1;
            }
            wait_release(key);
            break;
        }
        case KEY_F5: {
            wait_release(key);
            char picked[MAX_DISKS][sizeof(entry[0].name)];     // 番号が変わるので、選んだディスクは名前で覚える
            int n = n_order;
            for (int i = 0; i < n; i++) {
                memcpy(picked[i], entry[order[i]].name, sizeof(picked[i]));
            }
            const char *msg = new_disk(&cur, 1);
            n_order = 0;
            for (int i = 0; i < n; i++) {
                for (int j = 0; j < n_files; j++) {
                    if (entry[j].is_file && compare(entry[j].name, picked[i]) == 0) {
                        order[n_order++] = j;
                        break;
                    }
                }
            }
            if (msg && *msg) {
                show_message(msg, 1);
            }
            if (n_files == 0) {
                return 0;
            }
            top = 0;
            draw_title();
            drawn_top = -1;
            break;
        }
        case KEY_ESC:
            return 0;
        default: {                      // 英数字なら、その文字で始まる次の項目へ (最後まで行ったら先頭から)
            int c = alnum(key_char);
            if (c == 0) {
                break;
            }
            for (int n = 1, i = cur; n < n_files; n++) {
                i = i + 1 < n_files ? i + 1 : 0;
                if (upper(entry[i].name[0]) == c) {
                    cur = i;
                    break;
                }
            }
            break;
        }
        }
    }
}

static int load_xdf(const struct tb_entry *e, uint32_t addr, int max, int dma)
{
    for (uint32_t pos = 0; pos < XDF_SIZE; ) {
        uint32_t len = max * TB_BLOCK;
        if (len > XDF_SIZE - pos) {
            len = XDF_SIZE - pos;
        }
        int r = tb_read(scsi_id, e->index, pos / TB_BLOCK, max, (void *)(addr + pos), len, dma);
        if (r != 0) {
            return r;
        }
        pos += len;
        ui_fill(23, 50 * (pos / 1024) / (XDF_SIZE / 1024), 16 * 16, 12, UI_CURSOR);
    }
    return 0;
}

// 選んだディスクを読んで起動する。起動できなければメッセージを返す
static const char *boot(uint32_t old_iocs)
{
    uint32_t need = PATCH_AREA + n_order * XDF_SIZE;
    if (need + MEM_1MB > mem_top) {
        set_result(BLUEFD68_R_NO_MEMORY);
        return "not enough memory";
    }
    uint32_t patch = (mem_top - need) & ~(MEM_1MB - 1);     // メモリ容量は 1MB 単位で設定する
    uint32_t image = patch + PATCH_AREA;

    memcpy((void *)patch, rom_patch, rom_patch_end - rom_patch);
    uint32_t *xdf = (uint32_t *)(patch + (xdf_data - rom_patch));
    struct drive_data *drive = (struct drive_data *)(patch + (drive_data - rom_patch));

    set_result(BLUEFD68_R_STARTED);
    int max = tb_max_blocks(scsi_id);
    if (max < 0) {
        recover();
        max = 1;
    }
    draw_box();
    for (int i = 0; i < n_order; i++) {
        const struct tb_entry *e = &entry[order[i]];
        ser_num("LOAD ", i);
        ser_line(" ", e->name);
        put(23, 13, UI_SUB, "loading ");
        print_num(i + 1);
        print(" of ");
        print_num(n_order);
        put(23, 14, UI_TEXT, "");
        print_name(e->name, 0, 50);
        if (can_save) {                 // 読んでいる間、残るかどうかが見えるように先に開く
            int ok = tb_write_open(scsi_id, e->index, i) == 0;
            if (ok) {
                *(uint8_t *)(patch + (sd_slots - rom_patch)) |= 1 << i;
                ser_num("SAVE ", i);
                ser_line("", "");
            }
            put(23, 15, ok ? UI_SUB : UI_MARK, ok ? "writes go to the SD card  " : "writes are not saved to SD");
        }
        ui_fill(23, 50, 16 * 16, 12, UI_BACK);
        int r = load_xdf(e, image, max, 1);
        if (r != 0) {                   // DMA で失敗したらプログラム転送でやり直す
            if (r < 0) {
                recover();
            }
            put(66, 13, UI_MARK, "retry");
            ui_fill(23, 50, 16 * 16, 12, UI_BACK);
            r = load_xdf(e, image, 1, 0);
            if (r != 0) {
                if (r < 0) {
                    recover();
                }
                set_result(BLUEFD68_R_READ_ERROR);
                return "read error";
            }
        }
        xdf[i] = image;
        image += XDF_SIZE;
    }
    if (*(uint8_t *)xdf[0] != 0x60) {   // ROM と同じ条件で確認する
        set_result(BLUEFD68_R_NOT_BOOTABLE);
        return "not a bootable disk";
    }
    drive[0].xdf_ptr = xdf[0];
    drive[1].xdf_ptr = xdf[1];
    *(uint32_t *)(patch + (sd_handler - rom_patch)) = *(volatile uint32_t *)(0x400 + 0xf5 * 4);
    *(uint8_t *)(patch + (sd_id - rom_patch)) = scsi_id;

    reset_dir();
    ser_line("BOOT", "");
    int start = _iocs_ontime().sec;
    while (elapsed(start) < 5)          // 送り終わるまで待つ
        ;
    set_result(BLUEFD68_R_BOOT);
    if (patch < SRAM_MEMSIZE) {
        set_memsize(SRAM_MEMSIZE, patch);
    }
    _iocs_b_intvcs(0x1f5, (void *)old_iocs);            // FD から起動したときと同じ状態に戻す
    ui_end();
    if (*(volatile uint8_t *)0xcbc >= 2) {
        flush_cache();                                  // 68020 以降ならキャッシュを消す
    }
    boot_patch(patch);
}

void menu_main(void)
{
    // 前回 SCSI の処理中に止まっていたら、今回は何もしない (電源を入れ直せば必ず通常の起動に戻れるように)
    if (BLUEFD68_HEADER->result == BLUEFD68_R_STARTED) {
        set_result(BLUEFD68_R_SKIPPED);
        return;
    }
    set_result(BLUEFD68_R_STARTED);
    ser_begin();
    uint32_t old_iocs = install_scsi_iocs();
    if (old_iocs == 0) {
        ser_error("no SCSI ROM");
        set_result(BLUEFD68_R_NO_SCSI);
        return;
    }
    print("\x1a\r\n  BlueFD68: searching for BlueSCSI (ESC: normal boot)\r\n");
    scsi_id = find_bluescsi(FIND_TIMEOUT);
    int count = scsi_id < 0 ? 0 : init_dir() < 0 ? -1 : read_list();
    if (count < 0) {                    // 1 回だけやり直す
        recover();
        count = init_dir() < 0 ? -1 : read_list();
        if (count < 0) {
            _iocs_s_reset();            // バスを解放してから通常の起動に進む
        }
    }
    if (count <= 0) {
        ser_error(scsi_id < 0 ? "BlueSCSI not found" : count < 0 ? "can't read the SD card" : "no disks");
        set_result(scsi_id < 0 ? BLUEFD68_R_NO_BLUESCSI : count < 0 ? BLUEFD68_R_LIST_ERROR : BLUEFD68_R_NO_XDF);
    } else {
        set_result(BLUEFD68_R_NORMAL);
        mem_top = MEM_1MB;
        while (mem_top < MEM_MAX && probe_mem(mem_top)) {
            mem_top += MEM_1MB;
        }
        // 前回の起動で開いたファイルがあれば、ここで閉じる
        int r = has_dirs ? tb_write_open(scsi_id, 0, TB_CLOSE_ALL) : 1;
        can_save = r == 0;
        if (r < 0) {
            recover();
        }
        read_auto();
        ui_begin();
        while (select_disks() > 0) {
            const char *msg = boot(old_iocs);
            if (can_save) {
                tb_write_open(scsi_id, 0, TB_CLOSE_ALL);
            }
            show_message(msg, !auto_boot);
            if (auto_boot) {                // 自動起動に失敗したら、通常の起動に進む
                break;
            }
            n_auto = 0;                     // フォルダを移っていれば、番号が合わない
        }
        reset_dir();
        ui_end();
    }
    ser_line("NORMAL BOOT", "");
    flush_keys();
    _iocs_b_intvcs(0x1f5, (void *)old_iocs);
    print("\x1a");
}
