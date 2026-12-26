/*
 * bluefd68 - 画面の飾り
 *
 * The MIT License (MIT)
 */

#include <stdint.h>
#include <x68k/iocs.h>
#include "bluefd68_ui.h"

#define TVRAM(plane, x, y)  ((uint8_t *)(0xe00000 + (plane) * 0x20000 + (y) * 128 + (x)))
#define TPALET              ((volatile uint16_t *)0xe82200)
#define CRTC_R21            (*(volatile uint16_t *)0xe8002a)
#define DIRECT()            (CRTC_R21 &= ~0x0300)           // 複数プレーンの同時書き込みとマスクを使わない
#define RGB(r, g, b)        ((g) << 11 | (r) << 6 | (b) << 1)
#define WIDTH               96
#define HEIGHT              512

static uint16_t saved[16];
static uint16_t saved_r21;
static const uint16_t palet[16] = {
    RGB(0, 1, 4),   RGB(12, 18, 23), RGB(31, 25, 6),  RGB(29, 30, 31),      // 地
    RGB(3, 6, 15),  RGB(12, 22, 31), RGB(31, 25, 6),  RGB(31, 31, 31),      // 見出しと操作の説明
    RGB(2, 13, 26), RGB(22, 29, 31), RGB(31, 30, 10), RGB(31, 31, 31),      // カーソルとバー
    RGB(2, 3, 9),   RGB(12, 19, 25), RGB(31, 25, 6),  RGB(26, 28, 30),      // 一覧
};

// 5 インチのフロッピーディスク
static const uint32_t icon[2][32] = {
    { 0x00000000, 0x3ffffffc, 0x7ffffffe, 0x700003fe, 0x700003f0, 0x7ffffff0,
      0x7ffffff0, 0x7ffffff0, 0x7ffffffe, 0x7ffffffe, 0x7ffffffe, 0x7ffffffe,
      0x7ffffffe, 0x7ffffffe, 0x7ffc3ffe, 0x7ff81ffe, 0x7ff00ffe, 0x7ff00ffe,
      0x7ff00ffe, 0x7ff00ffe, 0x7ff81ffe, 0x7ffc3ffe, 0x7ffffffe, 0x7ffffffe,
      0x7ffe7ffe, 0x7ffc3ffe, 0x7ffc3ffe, 0x7ffc3ffe, 0x7ffc3ffe, 0x7ffc3ffe,
      0x3ffffffc, 0x00000000 },
    { 0x00000000, 0x00000000, 0x00000000, 0x0ffffc00, 0x0ffffc00, 0x0ffffc00,
      0x0ffffc00, 0x0c000c00, 0x0ffffc00, 0x0ffffc00, 0x00000000, 0x00000000,
      0x00018000, 0x0007e000, 0x000c3000, 0x00181800, 0x00100800, 0x00300c00,
      0x00300c00, 0x00100800, 0x00181800, 0x000c3000, 0x0007e000, 0x00018000,
      0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
      0x00000000, 0x00000000 }
};

void ui_fill(int x, int w, int y, int h, int back)
{
    DIRECT();
    for (int p = 0; p < 2; p++) {
        uint8_t c = back >> p & 1 ? 0xff : 0;
        for (int i = 0; i < h; i++) {
            uint8_t *d = TVRAM(2 + p, x, y + i);
            int n = w;
            if (((uint32_t)d & 1) == 0) {
                uint32_t l = c ? 0xffffffff : 0;
                for (; n >= 4; n -= 4, d += 4) {
                    *(uint32_t *)d = l;
                }
            }
            for (; n > 0; n--) {
                *d++ = c;
            }
        }
    }
}

void ui_clear(void)
{
    _iocs_b_color(UI_TEXT);
    _iocs_b_print("\x1a");
    ui_fill(0, WIDTH, 0, HEIGHT, UI_BACK);
}

void ui_begin(void)
{
    saved_r21 = CRTC_R21;
    ui_clear();
    for (int i = 0; i < 16; i++) {
        saved[i] = TPALET[i];
        TPALET[i] = palet[i];
    }
}

void ui_end(void)
{
    ui_clear();
    for (int i = 0; i < 16; i++) {
        TPALET[i] = saved[i];
    }
    CRTC_R21 = saved_r21;
}

void ui_scroll(int x, int w, int y, int h, int up)
{
    DIRECT();
    int step = up ? 128 : -128;
    for (int p = 0; p < 2; p++) {
        uint8_t *d = TVRAM(p, x, up ? y : y + h - 1);
        for (int i = h - 16; i > 0; i--, d += step) {
            uint32_t *t = (uint32_t *)d;
            uint32_t *s = (uint32_t *)(d + step * 16);
            for (int n = w >> 2; n > 0; n--) {
                *t++ = *s++;
            }
        }
    }
}

void ui_title(int x, int y, const char *s)
{
    struct iocs_fntbuf f;
    for (; *s; s++, x += 2) {
        _iocs_fntget(8, *s, &f);
        DIRECT();
        for (int i = 0; i < 32; i++) {
            uint32_t b = f.buffer[i >> 1];
            uint32_t w = 0;
            for (int j = 0; j < 8; j++) {
                w |= (b >> j & 1) * 3 << (j * 2);
            }
            *(uint16_t *)TVRAM(0, x, y + i) = w;                    // 下半分は色を変える
            *(uint16_t *)TVRAM(1, x, y + i) = i < 17 ? w : 0;
        }
    }
}

void ui_icon(int x, int y)
{
    DIRECT();
    for (int p = 0; p < 2; p++) {
        for (int i = 0; i < 32; i++) {
            *(uint32_t *)TVRAM(p, x, y + i) = icon[p][i];
        }
    }
}
