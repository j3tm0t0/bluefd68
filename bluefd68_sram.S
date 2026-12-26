/*
 * bluefd68 - SRAM に置く部分。本体をメインメモリに写して実行する
 *
 * The MIT License (MIT)
 */

    .global bluefd68_image
    .global bluefd68_image_end

    .equ    LOAD, 0x8000            // bluefd68.ld と同じ番地

    .data
    .even
bluefd68_image:
    bra.s   start
    .ascii  "SDMENU01"
    .word   0                       // old_bootdev
    .long   0                       // old_ramboot
    .byte   0                       // old_usage
    .byte   10                      // timeout
mem_orig:
    .long   0                       // mem_orig
    .long   0                       // mem_set
length:
    .long   body_end - body
sum:
    .long   0                       // 組み込むときに計算する
    .byte   0                       // auto_once
    .byte   0                       // result
    .space  34*2                    // auto_name

start:
    movem.l %d0-%d7/%a0-%a6,%sp@-

    // 前回の起動で減らしたメモリ容量を元に戻す (本体が壊れていても戻るように、ここで行う)
    lea.l   %pc@(mem_orig),%a0
    move.l  %a0@,%d0
    beq     2f
    move.l  %d0,%d1                 // 1MB 単位の値でなければ、壊れているので使わない
    andi.l  #0xff0fffff,%d1
    bne     2f
    move.b  #0x31,0xe8e00d          // SRAM 書き込み許可
    move.l  0xed0008,%d1
    cmp.l   %a0@(4),%d1
    bne     1f                      // ほかで変更されていたら触らない
    move.l  %d0,0xed0008
1:
    clr.l   %a0@
    move.b  #0x00,0xe8e00d
2:
    // 本体が壊れていたら何もせず ROM に戻る
    move.l  %pc@(length),%d0
    beq     9f
    cmpi.l  #0x3f00-(body-bluefd68_image),%d0 // SRAM に入る大きさか
    bhi     9f
    lea.l   %pc@(body),%a0
    move.l  %d0,%d3
    moveq.l #0,%d1
    moveq.l #0,%d2
1:
    move.b  %a0@+,%d1
    add.l   %d1,%d2
    subq.l  #1,%d3
    bne     1b
    cmp.l   %pc@(sum),%d2
    bne     9f

    lea.l   %pc@(body),%a0
    lea.l   LOAD,%a1
1:
    move.b  %a0@+,%a1@+
    subq.l  #1,%d0
    bne     1b
    cmpi.b  #2,0x0cbc               // 68020 以降なら命令キャッシュを消す
    bcs     2f
    moveq.l #3,%d1
    move.w  #0xac,%d0
    trap    #15                     // _SYS_STAT
2:
    move.l  %sp,%a6
    lea.l   LOAD,%sp
    move.l  %a6,%sp@-
    jsr     LOAD
    move.l  %sp@+,%sp
9:
    movem.l %sp@+,%d0-%d7/%a0-%a6
    rts                             // ROM が標準の順番で起動を続ける

    .even
body:
    .incbin "bluefd68.bin"
body_end:
    .even
bluefd68_image_end:

    .end
