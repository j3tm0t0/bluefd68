/*
 * bluefd68 - 画面の飾り
 *
 * 文字は IOCS でテキスト画面のプレーン 0, 1 に描き、背景はプレーン 2, 3 で塗り分ける。
 * パレットの番号は「背景の種類 * 4 + 文字の色」になるので、文字を描き直さずに背景だけを変えられる。
 *
 * The MIT License (MIT)
 */
#ifndef BLUEFD68_UI_H
#define BLUEFD68_UI_H

enum { UI_BACK, UI_BAR, UI_CURSOR, UI_PANEL };          // 背景の種類
enum { UI_SUB = 1, UI_MARK, UI_TEXT };                  // 文字の色

void ui_begin(void);                                    // 色を設定する
void ui_end(void);                                      // 画面と色を元に戻す
void ui_clear(void);
void ui_fill(int x, int w, int y, int h, int back);     // 背景を塗る (x, w は 8 ドット単位、y, h はドット単位)
void ui_scroll(int x, int w, int y, int h, int up);     // 文字だけを 1 行 (16 ドット) 動かす
void ui_title(int x, int y, const char *s);             // 縦横 2 倍の文字
void ui_icon(int x, int y);

#endif
