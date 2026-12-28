/*
 * Copyright (c) 2025 Yuichi Nakamura (@yunkya2)
 * Copyright (c) 2026 j3tm0t0 (ディスクの入れ替えキー、範囲の検査)
 *
 * xdfboot (https://github.com/yunkya2/xdfboot) の rompatch.S に、ディスクの入れ替えキー、範囲の検査、SDカードへの書き込みを追加し、
 * _B_DRVCHK の ROM の呼び先を直したもの
 *
 * The MIT License (MIT)
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

    .global rom_patch
    .global rom_patch_end

//#undef DEBUG

rom_patch:
    // ROMのFD関連IOCS処理アドレスを保存
    lea.l   %pc@(rom_iocs_org),%a0
    lea.l   0x0400+0x40*4,%a1
    moveq.l #16-1,%d0
1:
    move.l  %a1@+,%a0@+
    dbra    %d0,1b

    // ROMのFD関連IOCS処理アドレスを書き換え
    lea.l   %pc@(new_iocs_tbl),%a0
    lea.l   0x0400+0x40*4,%a1
    moveq.l #16-1,%d0
1:
    move.w  %a0@+,%d1
    beq     2f                  // SASI専用コールはスキップ
    lea.l   %a0@(-2,%d1:w),%a2
    move.l  %a2,%a1@
2:
    addq.l  #4,%a1
    dbra    %d0,1b

#ifdef SWAP_KEY
    // ディスクが2枚以上あれば、キーボード割り込みに入れ替えキーの処理を加える
    move.l  %pc@(xdf_data+4),%d0
    beq     3f
    lea.l   %pc@(key_org),%a0
    move.l  KEY_VECTOR,%a0@
    lea.l   %pc@(key_int),%a0
    move.l  %a0,KEY_VECTOR
3:
#endif

    // FDのブートセクタを$002000-にロードしてジャンプ
    move.w  #0x9070,%d1
    move.l  #0x03000001,%d2
    move.l  #0x00000400,%d3
    lea.l   0x00002000,%a1
    moveq.l #0x46,%d0
    move.l  %a1,%sp@-
    trap    #15                 // _B_READ
    move.l  %sp@+,%a1
    move.b  #0x90,0x09e0        // 起動ユニット番号(PDA)
    jmp     %a1@

rom_iocs_org:   .space  4*16

new_iocs_tbl:
    .word   b_seek-.        // 0x40 _B_SEEK
    .word   b_verify-.      // 0x41 _B_VERIFY
    .word   b_readdi-.      // 0x42 _B_READI
    .word   0               // 0x43 _B_DSKINI
    .word   b_drvsns-.      // 0x44 _B_DRVSNS
    .word   b_write-.       // 0x45 _B_WRITE
    .word   b_read-.        // 0x46 _B_READ
    .word   b_recali-.      // 0x47 _B_RECALI
    .word   0               // 0x48 _B_ASSIGN
    .word   b_writed-.      // 0x49 _B_WRITED
    .word   b_readid-.      // 0x4a _B_READID
    .word   0               // 0x4b _B_BADFMT
    .word   b_readdl-.      // 0x4c _B_READDL
    .word   b_format-.      // 0x4d _B_FORMAT
    .word   b_drvchk-.      // 0x4e _B_DRVCHK
    .word   b_eject-.       // 0x4f _B_EJECT

    .global sd_handler
    .global sd_slots
    .global sd_id
    .global xdf_data
    .global drive_data

// XDFデータへのポインタ

xdf_data:
    .space  4*8

// 各ドライブごとのデータ (8bytes)
// +0.l: XDFデータへのポインタ (0ならディスクなし)
// +4.b: ドライブの状態 (IOCS _B_DRVCHK d2.w=0 で返す値)
// +5.b: ディスク交換フラグ (IOCS _B_DRVCHK d2.w=8 で返す値)
// +6.b: 使用中のXDFデータ番号

drive_data:
    .space  8*4

    .even

// d1.wのPDAからドライブデータのアドレスをa0に取得する
get_drive_data:
    move.w  %d1,%d0
    lsr.w   #8,%d0
    andi.w  #3,%d0
    lsl.w   #3,%d0
    lea.l   %pc@(drive_data,%d0:w),%a0
    rts

// 破損データの読み書き。イメージには破損データの印がないので、2HD なら普通の読み書きと同じ
b_writed:
    cmpi.w  #0x9000,%d1
    bcs     9f
    cmpi.w  #0x9400,%d1
    bcs     b_write
9:
    move.l  %pc@(rom_iocs_org+4*0x9),%sp@-
    rts

b_readdl:
    cmpi.w  #0x9000,%d1
    bcs     9f
    cmpi.w  #0x9400,%d1
    bcs     b_read
9:
    move.l  %pc@(rom_iocs_org+4*0xc),%sp@-
    rts

// d2.lのシーク位置をオフセットに変換する
get_disk_offset:
    move.l  %d2,%d0
    sub.b   #1,%d2          // セクタ番号を0オリジンに
    lsr.w   #8,%d0          // サイド番号
    lsl.w   #3,%d0          // *8 (1トラックあたりのセクタ数)
    or.b    %d2,%d0
    clr.w   %d2
    swap    %d2
    andi.w  #0x00ff,%d2     // トラック番号
    lsl.w   #4,%d2          // *16 (1シリンダあたりのセクタ数)
    or.w    %d0,%d2         // セクタオフセット
    lsl.l   #8,%d2          // *256
    lsl.l   #2,%d2          // *4 (セクタサイズ)
    rts

// d2.lのオフセットからd3.lバイトがディスクの範囲外か、d3.lが0ならキャリーを立てる
check_range:
    movem.l %d0/%d3,%sp@-
    move.l  #1232*1024,%d0
    sub.l   %d2,%d0                 // 残りのバイト数
    bcs     1f
    subq.l  #1,%d3
    bcs     1f
    cmp.l   %d0,%d3
    eori.b  #1,%ccr                 // d3-1 >= 残り なら範囲外
1:
    movem.l %sp@+,%d0/%d3
    rts

//////////////////////////////////////////////////////////////////////////////

b_seek:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9400,%d1
    bcc     9f

b_seek_common:                      // ステータスコードST0を返す
b_readdi:
    bsr     get_drive_data
    move.l  %a0@,%d0
    beq     8f                      // ディスクがない

    move.w  %d1,%d0                 // ディスクがある場合
    andi.w  #0x0300,%d0             // ST0:コマンド正常終了
5:
    swap    %d0
    clr.w   %d0
    rts
8:
    move.w  %d1,%d0                 // ディスクがない場合
    andi.w  #0x0300,%d0             // ST0:異常終了 notready
    ori.w   #0x6800,%d0
    bra     5b

9:
    move.l  %pc@(rom_iocs_org+4*0x0),%sp@-
    rts

//////////////////////////////////////////////////////////////////////////////

b_verify:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9400,%d1
    bcs     b_seek_common           // ステータスコードを返すのみ
9:
    move.l  %pc@(rom_iocs_org+4*0x1),%sp@-
    rts

//////////////////////////////////////////////////////////////////////////////

b_drvsns:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9400,%d1
    bcc     9f

                                    // ステータスコードST3を返す
    bsr     get_drive_data
    move.l  %a0@,%d0
    beq     8f                      // ディスクがない

    move.w  %d1,%d0                 // ディスクがある場合
    andi.w  #0x0300,%d0             // ST3:ready
    ori.w   #0x3000,%d0
5:
    swap    %d0
    clr.w   %d0
    rts

8:
    move.w  %d1,%d0                 // ディスクがない場合
    andi.w  #0x0300,%d0             // ST3:notready
    bra     5b

9:
    move.l  %pc@(rom_iocs_org+4*0x4),%sp@-
    rts

//////////////////////////////////////////////////////////////////////////////

b_write:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9400,%d1
    bcc     9f

#ifdef DEBUG
    movem.l %d1-%d3/%a1,%sp@-
    lea.l   %pc@(b_write_str),%a1
    bsr     puts
    move.w  %d1,%d0
    bsr     puthex4
    bsr     putspc
    move.l  %d2,%d0
    bsr     puthex8
    bsr     putspc
    move.l  %d3,%d0
    bsr     puthex8
    lea.l   %pc@(crlf_str),%a1
    bsr     puts
    movem.l %sp@+,%d1-%d3/%a1
#endif

    movem.l %d1-%d3,%sp@-

    bsr     get_disk_offset
    bsr     get_drive_data
    move.l  %a0@,%d0
    beq     8f                      // ディスクがない

    bsr     check_range
    bcs     7f                      // ディスクの範囲外
    move.l  %d0,%a0
    add.l   %d2,%a0                 // ディスクデータの書き込みアドレス
1:
    move.b  %a1@+,%a0@+
    subq.l  #1,%d3
    bne     1b

    move.l  %sp@(8),%d3
    bsr     sd_write
    bne     6f                      // SDカードに書けなかった

    movem.l %sp@+,%d1-%d3
    move.w  %d1,%d0                 // 書き込み正常終了
    andi.w  #0x0300,%d0             // ST0:コマンド正常終了
5:
    swap    %d0
    clr.w   %d0
    rts

6:
    movem.l %sp@+,%d1-%d3
    move.w  %d1,%d0
    andi.w  #0x0300,%d0             // ST0:異常終了 ST1:データエラー
    ori.w   #0x4020,%d0
    bra     5b

7:
    movem.l %sp@+,%d1-%d3
    move.w  %d1,%d0
    andi.w  #0x0300,%d0             // ST0:異常終了 ST1:セクタが見つからない
    ori.w   #0x4004,%d0
    bra     5b

8:
    movem.l %sp@+,%d1-%d3
    move.w  %d1,%d0                 // ディスクがない場合
    andi.w  #0x0300,%d0             // ST0:異常終了 notready
    ori.w   #0x6800,%d0
    bra     5b

9:
    move.l  %pc@(rom_iocs_org+4*0x5),%sp@-
    rts

//////////////////////////////////////////////////////////////////////////////
//  SDカードへの書き込み (xdfboot の rompatch.S に追加した部分)
//
//  メモリ上のディスクに書いたセクタを、BlueSCSI のファイルの同じ位置にも書く。
//  起動したソフトの環境では SCSI IOCS が組み込まれていないことがあるので、ROM の処理を直接呼ぶ。

    .equ    S_RESET,0
    .equ    S_SELECT,1
    .equ    S_CMDOUT,3
    .equ    S_STSIN,6
    .equ    S_MSGIN,7
    .equ    S_PHASE,9
    .equ    S_DATAOUTI,12
    .equ    SD_SECTORS,8            // 1回に送るセクタ数

// d0.l のディスクの、d2.l の位置から d3.l バイトを SDカードに書く。書けなければ Z を下ろす (d0 以外は変えない)
sd_write:
    movem.l %d1-%d7/%a0-%a4,%sp@-
    lea.l   %pc@(xdf_data),%a0      // ディスクの番号
    moveq.l #-1,%d6
1:
    addq.l  #1,%d6
    cmp.l   %a0@+,%d0
    bne     1b
    move.b  %pc@(sd_slots),%d1
    btst    %d6,%d1
    beq     8f                      // メモリだけに書くディスク

    lea.l   %pc@(sd_cdb),%a3
    move.w  %d6,%d1                 // 前に書けなかった範囲があれば、合わせて書く (メモリとSDカードの中身を揃える)
    lsl.w   #3,%d1
    lea.l   %pc@(sd_failed),%a2
    adda.w  %d1,%a2
    move.b  %d6,%a3@(2)
    move.l  %d0,%a4
    move.l  %d2,%d5                 // セクタの途中から、または途中までなら、セクタ全体を書く
    add.l   %d3,%d5
    addi.l  #1023,%d5
    moveq.l #10,%d0
    lsr.l   %d0,%d5
    lsr.l   %d0,%d2
    tst.w   %a2@(2)
    beq     1f
    cmp.w   %a2@,%d2
    bls     0f
    move.w  %a2@,%d2
0:
    cmp.w   %a2@(2),%d5
    bcc     1f
    move.w  %a2@(2),%d5
1:
    move.w  %d2,%a2@                // 書き終わるまでは、書けなかったことにしておく
    move.w  %d5,%a2@(2)
    bset    #0,%a3@(sd_busy-sd_cdb)
    bne     7f                      // 割り込みから、書き込みの途中に呼ばれた
    move.w  %d5,%sp@-
    move.w  %d2,%sp@-
    sub.l   %d2,%d5                 // セクタ数
    move.l  %d2,%d1
    lsl.l   %d0,%d1
    add.l   %d1,%a4                 // メモリの番地
    add.w   %d2,%d2                 // 512バイト単位の位置
2:
    moveq.l #SD_SECTORS,%d7
    cmp.l   %d7,%d5
    bcc     3f
    move.l  %d5,%d7
3:
    move.w  %d2,%a3@(4)
    move.b  %d7,%d0
    add.b   %d0,%d0
    move.b  %d0,%a3@(6)
    add.w   %d0,%d2
    sub.l   %d7,%d5
    moveq.l #10,%d0
    lsl.l   %d0,%d7                 // バイト数
    moveq.l #4-1,%d6                // バスリセットのあとの1回目は、必ず CHECK CONDITION になる
4:
    bsr     sd_command
    beq     5f
    dbra    %d6,4b
    addq.l  #4,%sp
    clr.b   %a3@(sd_busy-sd_cdb)
7:
    moveq.l #1,%d0
    bra     9f
5:
    add.l   %d7,%a4
    tst.l   %d5
    bne     2b
    move.l  %sp@+,%d0
    cmp.l   %a2@,%d0
    bne     6f                      // 書いている間に、割り込みからの分が増えた
    clr.w   %a2@(2)
6:
    clr.b   %a3@(sd_busy-sd_cdb)
8:
    moveq.l #0,%d0
9:
    movem.l %sp@+,%d1-%d7/%a0-%a4   // フラグは変わらない
    rts

// a3 の CDB と a4 から d7.l バイトを送る。成功すれば Z を立てる (d0/d1/d3/d4/a1 を壊す)
sd_command:
    movem.l %d5-%d6,%sp@-
    moveq.l #0,%d4
    move.b  %pc@(sd_id),%d4
    moveq.l #S_SELECT,%d1
    bsr     sd_scsi
    tst.l   %d0
    bne     8f                      // 応答がない
    moveq.l #10,%d3
    move.l  %a3,%a1
    moveq.l #S_CMDOUT,%d1
    bsr     sd_scsi
    addq.l  #1,%d0
    beq     7f
    st      %a3@(sd_status-sd_cdb)
    moveq.l #0,%d6                  // データを送った
1:
    move.l  #0x100000,%d5           // SDカードの書き込みを待つ回数 (割り込み禁止でも終わるように、時計は使わない)
    move.b  0x0cbc,%d0              // 速いCPUでは増やす
    lsr.b   #1,%d0
    lsl.l   %d0,%d5
2:
    moveq.l #S_PHASE,%d1
    bsr     sd_scsi
    tst.b   %d0
    bmi     3f                      // REQ
    subq.l  #1,%d5
    bne     2b
    bra     7f
3:
    andi.w  #7,%d0
    beq     4f                      // データアウト
    subq.w  #3,%d0
    beq     5f                      // ステータス
    subq.w  #4,%d0
    bne     7f
    lea.l   %a3@(sd_message-sd_cdb),%a1     // メッセージイン
    moveq.l #S_MSGIN,%d1
    bsr     sd_scsi
    tst.l   %d0
    bne     7f
    tst.b   %a3@(sd_status-sd_cdb)
    bra     9f
4:
    tst.w   %d6
    bne     7f
    moveq.l #1,%d6
    move.l  %d7,%d3
    move.l  %a4,%a1
    moveq.l #S_DATAOUTI,%d1
    bra     6f
5:
    cmpi.b  #0xff,%a3@(sd_status-sd_cdb)
    bne     7f                      // もう受け取った
    lea.l   %a3@(sd_status-sd_cdb),%a1
    moveq.l #S_STSIN,%d1
6:
    bsr     sd_scsi
    tst.l   %d0
    beq     1b
7:
    moveq.l #S_RESET,%d1            // 途中で失敗した。バスを空ける
    bsr     sd_scsi
8:
    moveq.l #1,%d0
9:
    movem.l %sp@+,%d5-%d6           // フラグは変わらない
    rts

sd_scsi:
    move.l  %pc@(sd_handler),%sp@-
    rts

sd_handler:     .long   0           // SCSI IOCS の処理先
sd_cdb:         .byte   0xd9,0x41,0,0,0,0,0,0,0,0
sd_status:      .byte   0
sd_message:     .byte   0
sd_slots:       .byte   0           // SDカードにも書くディスク (bit0:0 ... bit6:6)
sd_id:          .byte   0
sd_busy:        .byte   0           // 書き込み中
    .even
sd_failed:      .space  8*8         // ディスクごとの、書けなかった範囲 (始まりのセクタ.w、終わり.w。終わりが 0 ならなし)

//////////////////////////////////////////////////////////////////////////////

b_read:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9400,%d1
    bcc     9f

#ifdef DEBUG
    movem.l %d1-%d3/%a1,%sp@-
    lea.l   %pc@(b_read_str),%a1
    bsr     puts
    move.w  %d1,%d0
    bsr     puthex4
    bsr     putspc
    move.l  %d2,%d0
    bsr     puthex8
    bsr     putspc
    move.l  %d3,%d0
    bsr     puthex8
    lea.l   %pc@(crlf_str),%a1
    bsr     puts
    movem.l %sp@+,%d1-%d3/%a1
#endif

    movem.l %d1-%d3,%sp@-

    bsr     get_disk_offset
    bsr     get_drive_data
    move.l  %a0@,%d0
    beq     8f                      // ディスクがない

    bsr     check_range
    bcs     7f                      // ディスクの範囲外
    move.l  %d0,%a0
    add.l   %d2,%a0                 // ディスクデータの読み出しアドレス
1:
    move.b  %a0@+,%a1@+
    subq.l  #1,%d3
    bne     1b

    movem.l %sp@+,%d1-%d3
    move.w  %d1,%d0                 // 読み出し正常終了
    andi.w  #0x0300,%d0             // ST0:コマンド正常終了
5:
    swap    %d0
    clr.w   %d0
    rts

7:
    movem.l %sp@+,%d1-%d3
    move.w  %d1,%d0
    andi.w  #0x0300,%d0             // ST0:異常終了 ST1:セクタが見つからない
    ori.w   #0x4004,%d0
    bra     5b

8:
    movem.l %sp@+,%d1-%d3
    move.w  %d1,%d0                 // ディスクがない場合
    andi.w  #0x0300,%d0             // ST0:異常終了 notready
    ori.w   #0x6800,%d0
    bra     5b

9:
    move.l  %pc@(rom_iocs_org+4*0x6),%sp@-
    rts

//////////////////////////////////////////////////////////////////////////////

b_recali:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9200,%d1             // ドライブ2,3は存在しない
    bcs     b_seek_common           // ステータスコードを返すのみ
9:
    move.w  %d1,%d0                 // ドライブが存在しないエラーを返す
    andi.w  #0x0300,%d0             // ST0:異常終了 fault notready
    ori.w   #0x5800,%d0
    swap    %d0
    clr.w   %d0
    rts

//////////////////////////////////////////////////////////////////////////////

b_readid:
    bra     b_seek_common           // ステータスコードを返すのみ

//////////////////////////////////////////////////////////////////////////////

b_format:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9400,%d1
    bcc     9f

    // 1トラックを d2.b で埋める。d2 = セクタ長.b トラック.b サイド.b 埋めるデータ.b、a1 = 8セクタ分の ID (C,H,R,N)
    movem.l %d1-%d4/%a1,%sp@-
    bsr     get_drive_data
    tst.l   %a0@
    beq     8f                      // ディスクがない
    move.l  %a0@,%a0
    move.l  %d2,%d3
    rol.l   #8,%d2
    cmpi.b  #3,%d2
    bne     7f                      // 1024バイト/セクタ以外は表せない
    lsl.l   #8,%d3
    clr.w   %d3                     // C,H,0,0
    moveq.l #0,%d1                  // 見つけたセクタ
    moveq.l #8-1,%d2
1:
    moveq.l #4-1,%d0
2:
    lsl.l   #8,%d4
    move.b  %a1@+,%d4
    dbra    %d0,2b
    eor.l   %d3,%d4
    cmpi.b  #3,%d4
    bne     7f
    lsr.l   #8,%d4
    subq.l  #1,%d4
    cmpi.l  #8,%d4
    bcc     7f
    bset    %d4,%d1
    dbra    %d2,1b
    cmpi.b  #0xff,%d1
    bne     7f                      // 1-8 がそろっていない

    moveq.l #0,%d2
    swap    %d3                     // C.b H.b
    move.b  %d3,%d2
    cmpi.w  #2,%d2
    bcc     7f
    lsr.w   #8,%d3
    cmpi.w  #77,%d3
    bcc     7f
    add.w   %d3,%d2
    add.w   %d3,%d2
    ext.l   %d2
    moveq.l #13,%d0
    lsl.l   %d0,%d2                 // ディスクの先頭からの位置
    move.l  %sp@(4),%d4             // 呼ばれたときの d2
    move.l  %a0,%d0
    adda.l  %d2,%a0
    move.l  #8*1024,%d3
    move.w  %d3,%d1
    subq.w  #1,%d1
3:
    move.b  %d4,%a0@+
    dbra    %d1,3b
    bsr     sd_write
    bne     7f                      // SDカードに書けなかった
    moveq.l #0,%d0
    bra     5f
7:
    move.w  #0x4020,%d0             // ST0:異常終了 ST1:データエラー
    bra     5f
8:
    move.w  #0x6800,%d0             // ST0:異常終了 notready
5:
    movem.l %sp@+,%d1-%d4/%a1
    move.w  %d1,%sp@-
    andi.w  #0x0300,%sp@
    or.w    %sp@+,%d0
    swap    %d0
    clr.w   %d0
    rts

9:
    move.l  %pc@(rom_iocs_org+4*0xd),%sp@-
    rts

//////////////////////////////////////////////////////////////////////////////

b_drvchk:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9400,%d1
    bcc     9f

    movem.l %d3/%a0-%a1,%sp@-

    bsr     get_drive_data

    moveq.l #0xffffffff,%d3         // 状態検査用マスク
    cmpi.w  #0,%d2
    beq     b_drvchk_0
    moveq.l #0xfffffff3,%d3
    cmpi.w  #9,%d2
    beq     b_drvchk_9

    cmpi.w  #8,%d2
    beq     b_drvchk_8

#ifdef DEBUG
    movem.l %d1-%d3/%a1,%sp@-
    lea.l   %pc@(b_drvchk_str),%a1
    bsr     puts
    move.w  %d1,%d0
    bsr     puthex4
    bsr     putspc
    move.w  %d2,%d0
    bsr     puthex4
    lea.l   %pc@(crlf_str),%a1
    bsr     puts
    movem.l %sp@+,%d1-%d3/%a1
#endif

    cmpi.w  #1,%d2
    beq     b_drvchk_1
    cmpi.w  #2,%d2
    beq     b_drvchk_2
    cmpi.w  #3,%d2
    beq     b_drvchk_3
    cmpi.w  #4,%d2
    beq     b_drvchk_4
    cmpi.w  #5,%d2
    beq     b_drvchk_5
    cmpi.w  #6,%d2
    beq     b_drvchk_6
    cmpi.w  #7,%d2
    beq     b_drvchk_7

b_drvchk_0:                         // 0:状態検査1
b_drvchk_9:                         // 9:状態検査2
    move.b  %a0@(4),%d0             // ドライブ状態取得
    andi.b  #0xf0,%d0
    tst.l   %a0@
    beq     1f
    ori.b   #0x02,%d0               // ディスクが挿入されている
    bra     2f
1:
    ori.b   #0x0c,%d0               // ディスクが挿入されていない
2:
    and.b   %d3,%d0
    movem.l %sp@+,%d3/%a0-%a1
    rts

b_drvchk_1:                         // 1:排出
    move.b  %a0@(4),%d0
    andi.b  #0x40,%d0               // 排出禁止チェック
    bne     b_drvchk_9              // 禁止中なら何もしない
    bsr     b_eject
    bra     b_drvchk_9

b_drvchk_2:                         // 2:排出禁止1
    ori.b   #0x50,%a0@(4)           // 排出禁止,排出禁止1をセット
    bra     b_drvchk_9

b_drvchk_3:                         // 3:排出許可1
    andi.b  #0xaf,%a0@(4)           // 排出禁止、排出禁止1をクリア
    btst    #5,%a0@(4)
    beq     b_drvchk_9              // 排出禁止2もクリア
    bset    #6,%a0@(4)
    bra     b_drvchk_9              // 排出禁止2がセットされている

b_drvchk_6:                         // 6:排出禁止2
    ori.b   #0x60,%a0@(4)           // 排出禁止,排出禁止2をセット
    bra     b_drvchk_9

b_drvchk_7:                         // 7:排出許可2
    andi.b  #0x9f,%a0@(4)           // 排出禁止、排出禁止2をクリア
    btst    #4,%a0@(4)
    beq     b_drvchk_9              // 排出禁止1もクリア
    bset    #6,%a0@(4)
    bra     b_drvchk_9              // 排出禁止1がセットされている

b_drvchk_4:                         // 4:ディスク未挿入時にLED点滅
    ori.b   #0x80,%a0@(4)
    bra     b_drvchk_9

b_drvchk_5:                         // 5:ディスク未挿入時にLED消灯
    andi.b  #0x7f,%a0@(4)
    bra     b_drvchk_9

b_drvchk_8:                         // 8:排出検査
#ifdef SWAP_KEY
    move.w  %sr,%sp@-
    ori.w   #0x0700,%sr             // 入れ替えキーの割り込みで付いた印を消さないように
#endif
    move.b  %a0@(5),%d0
    move.b  #0x01,%a0@(5)           // 状態変化なし
#ifdef SWAP_KEY
    move.w  %sp@+,%sr
#endif
    movem.l %sp@+,%d3/%a0-%a1
    rts

9:
    move.l  %pc@(rom_iocs_org+4*0xe),%sp@-
    rts

//////////////////////////////////////////////////////////////////////////////

b_eject:
    cmpi.w  #0x9000,%d1
    bcs     9f                      // 2HDでない場合はROMルーチンを呼ぶ
    cmpi.w  #0x9400,%d1
    bcc     9f

    move.l  %a1,%sp@-
    bsr     get_drive_data
    move.b  #0xff,%a0@(5)           // 次回の排出検査で状態変化ありを返す

    moveq.l #0,%d0                  // ディスク交換処理
    move.b  %a0@(6),%d0
    bne     1f                      // 交換されていた
    moveq.l #1,%d0
1:
    addq.l  #1,%d0
    lsl.l   #2,%d0
    lea.l   %pc@(xdf_data),%a1
    move.l  %a1@(%d0.w),%a0@        // 交換先のXDFデータポインタ取得
    beq     2f                      // 交換先ディスクがない
    lsr.w   #2,%d0
    move.b  %d0,%a0@(6)             // 使用中のXDFデータ番号更新
    move.l  %sp@+,%a1
    rts
2:
    move.b  #1,%a0@(6)              // 使用中のXDFデータ番号をリセット
    move.l  %sp@+,%a1
    rts

9:
    move.l  %pc@(rom_iocs_org+4*0xf),%sp@-
    rts


//////////////////////////////////////////////////////////////////////////////
//  ディスクの入れ替えキー (xdfboot の rompatch.S に追加した部分)
//
//  OPT.2 + 数字 (0-6) でドライブ0、SHIFT も押すとドライブ1 を、その番号のディスクに入れ替える。
//  数字を押している間はディスクなしにして、離したときに入れる。

#ifdef SWAP_KEY

    .equ    KEY_VECTOR,0x4c*4       // MFP のキーボード受信割り込み
    .equ    KEY_BITMAP,0x0800       // IOCS のキーの状態
    .equ    KEY_COUNT,0x0812        // IOCS のキーバッファにある数.w、書き込み位置.l
    .equ    CPU_TYPE,0x0cbc

key_int:
    move.l  %a0,%sp@-
    lea.l   %pc@(key_count),%a0     // 数字をソフトに渡さないように、バッファの状態を控える
    move.w  KEY_COUNT,%a0@
    move.l  KEY_COUNT+2,%a0@(2)
    move.l  %sp@+,%a0

    tst.b   CPU_TYPE                // 元の処理を、割り込みが起きたときと同じ形で呼ぶ
    beq     1f
    clr.w   %sp@-                   // 68010以降の例外フレーム
1:
    pea.l   %pc@(key_after)
    move.w  %sr,%sp@-
    move.l  %pc@(key_org),%sp@-
    rts

key_after:
    movem.l %d0-%d2/%a0-%a2,%sp@-
    lea.l   %pc@(swap_num),%a2

    moveq.l #0,%d0                  // d0.w = 数字キーの状態 (bit0:0 ... bit6:6)
    move.b  KEY_BITMAP,%d0
    lsr.w   #1,%d0
    andi.w  #0x7e,%d0
    btst    #3,KEY_BITMAP+1
    beq     1f
    addq.w  #1,%d0
1:

    moveq.l #0,%d1
    move.b  %a2@,%d1
    beq     3f

    subq.w  #1,%d1                  // 入れ替え中
    btst    %d1,%d0
    bne     8f                      // まだ押している
    clr.b   %a2@
    moveq.l #0,%d2
    move.b  %a2@(1),%d2
    lea.l   %pc@(drive_data),%a0
    adda.w  %d2,%a0
    move.b  %d1,%a0@(6)             // 使用中のXDFデータ番号
    lsl.w   #2,%d1
    lea.l   %pc@(xdf_data),%a1
    move.l  %a1@(%d1:w),%a0@
    move.b  #0xff,%a0@(5)           // 次回の排出検査で状態変化ありを返す
    bra     8f

3:
    btst    #3,KEY_BITMAP+0xe       // OPT.2
    beq     9f
    tst.w   %d0
    beq     9f
    moveq.l #-1,%d1
4:
    addq.w  #1,%d1
    btst    %d1,%d0
    beq     4b
    move.w  %d1,%d2
    lsl.w   #2,%d2
    lea.l   %pc@(xdf_data),%a1
    tst.l   %a1@(%d2:w)
    beq     9f                      // その番号のディスクはない

    moveq.l #0,%d2
    btst    #0,KEY_BITMAP+0xe       // SHIFT
    beq     5f
    moveq.l #8,%d2
5:
    lea.l   %pc@(drive_data),%a0
    adda.w  %d2,%a0
    btst    #6,%a0@(4)
    bne     9f                      // 排出禁止中は入れ替えない
    clr.l   %a0@                    // ディスクなしにする
    move.b  #0xff,%a0@(5)
    move.b  %d2,%a2@(1)
    addq.w  #1,%d1
    move.b  %d1,%a2@

8:
    lea.l   %pc@(key_count),%a0     // 今回入ったキーを取り消す
    move.w  %a0@,KEY_COUNT
    move.l  %a0@(2),KEY_COUNT+2
9:
    movem.l %sp@+,%d0-%d2/%a0-%a2
    rte

key_org:        .long   0
key_count:      .word   0
                .long   0
swap_num:       .byte   0           // 入れ替え中のディスクの番号+1 (0:していない)
swap_drive:     .byte   0           // 入れ替えるドライブの drive_data での位置
    .even

#endif

//////////////////////////////////////////////////////////////////////////////
//  for debug

#ifdef DEBUG

putspc:
    moveq.l #' ',%d1
putchar:
    movem.l %d0-%d1/%a0-%a1,%sp@-
//    moveq.l #0x20,%d0         // _B_PUTC
    moveq.l #0x35,%d0           // _OUT232C
    trap    #15
    movem.l %sp@+,%d0-%d1/%a0-%a1
    rts

puts:
    movem.l %d0-%d1/%a0-%a1,%sp@-
    moveq.l #0,%d1
1:
    move.b  %a1@+,%d1
    beq     1f
    bsr     putchar
    bra     1b
1:
    movem.l %sp@+,%d0-%d1/%a0-%a1
    rts

puthex2:
    movem.l %d0-%d1/%a1,%sp@-
    moveq.l #0,%d1
    lea.l   %pc@(hexchr),%a1
    lsr.w   #4,%d0
    and.w   #0x0f,%d0
    move.b  %a1@(%d0:w),%d1
    bsr     putchar
    move.l  %sp@,%d0
    and.w   #0x0f,%d0
    move.b  %a1@(%d0:w),%d1
    bsr     putchar
    movem.l %sp@+,%d0-%d1/%a1
    rts

puthex4:
    ror.w   #8,%d0
    bsr     puthex2
    ror.w   #8,%d0
    bsr     puthex2
    rts

puthex8:
    swap    %d0
    bsr     puthex4
    swap    %d0
    bsr     puthex4
    rts

hexchr:         .ascii "0123456789ABCDEF"

b_read_str:     .asciz  "READ:"
b_write_str:    .asciz  "WRITE:"
b_drvchk_str:   .asciz  "DRVCHK:"
crlf_str:       .asciz  "\r\n"

    .even

#endif

//////////////////////////////////////////////////////////////////////////////

rom_patch_end:

    .end
