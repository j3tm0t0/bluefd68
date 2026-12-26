/*
 * bluefd68 - 本体の入口と、C で書けない部分
 *
 * The MIT License (MIT)
 */

    .global _start
    .global can_read
    .global probe_mem
    .global flush_cache
    .global boot_patch

    .text
_start:
    lea.l   __bss_start,%a0
    lea.l   __bss_end,%a1
1:
    cmp.l   %a1,%a0
    bcc     2f
    clr.b   %a0@+
    bra     1b
2:
    jmp     menu_main

// int can_read(uint32_t addr): 読める番地なら 1、バスエラーになるなら 0 を返す
can_read:
    move.l  %sp@(4),%a0
    move.w  %sr,%sp@-
    ori.w   #0x0700,%sr
    move.l  0x0008,%a1
    move.l  %sp,%d1
    move.l  #8f,0x0008
    nop
    tst.w   %a0@
    nop
    moveq.l #1,%d0
    bra     9f
8:
    moveq.l #0,%d0
9:
    move.l  %d1,%sp                 // バスエラーの例外フレームを捨てる
    move.l  %a1,0x0008
    move.w  %sp@+,%sr
    rts

// void flush_cache(void): キャッシュを消す (IPL ROM 1.3 以降)
flush_cache:
    moveq.l #3,%d1
    move.w  #0xac,%d0
    trap    #15                     // _SYS_STAT
    rts

// int probe_mem(void *addr): 読み書きできるメモリなら 1 を返す (中身は変えない)
// ROM の番地など、読めない番地ならバスエラーになるので 0 を返す
probe_mem:
    move.l  %sp@(4),%a0
    move.w  %sr,%sp@-
    ori.w   #0x0700,%sr
    move.l  0x0008,%a1
    move.l  %sp,%d1
    move.l  #8f,0x0008
    nop
    move.l  %a0@,%d0
    move.l  #0x55aa1234,%a0@
    nop
    cmpi.l  #0x55aa1234,%a0@
    bne     7f
    move.l  #0xaa55edcb,%a0@
    nop
    cmpi.l  #0xaa55edcb,%a0@
    bne     7f
    move.l  %d0,%a0@
    nop
    moveq.l #1,%d0
    bra     9f
7:
    move.l  %d0,%a0@
    nop
8:
    moveq.l #0,%d0
9:
    move.l  %d1,%sp                 // バスエラーの例外フレームを捨てる
    move.l  %a1,0x0008
    move.w  %sp@+,%sr
    rts

// void boot_patch(void *patch): 写した rompatch へ飛ぶ (戻らない)
boot_patch:
    move.l  %sp@(4),%a0
    lea.l   0x2000,%sp
    jmp     %a0@

    .end
