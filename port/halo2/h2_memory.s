// port/halo2/h2_memory.s: Halo 2 guest memory/libc helpers (memcpy, memmove,
// memset, memcmp, on_exit, atexit, sqrtf) compiled as unbiased arm64-32 guest
// routines translated with x28 = 4 GiB-aligned base and x27 = scratch.
// This assembly is linked into halo2_guest.elf and translated by scripts/halo2/translate.py
// (so loads/stores through x3/x4 are translated automatically via x28, and no
// hardcoded 0x10000000000 address appears anywhere).
    .text
    .p2align 2

    .globl memcpy
    .globl memmove
    .type memcpy, %function
    .type memmove, %function
memcpy:
memmove:
    mov     w2, w2
    mov     w3, w0
    mov     w4, w1
    sub     w5, w0, w1
    cmp     w5, w2
    b.lo    5f
    subs    x2, x2, #32
    b.lo    2f
1:  ldp     q0, q1, [x4], #32
    stp     q0, q1, [x3], #32
    subs    x2, x2, #32
    b.hs    1b
2:  adds    x2, x2, #24
    b.lo    4f
3:  ldr     x5, [x4], #8
    str     x5, [x3], #8
    subs    x2, x2, #8
    b.hs    3b
4:  adds    x2, x2, #8
    b.eq    11f
12: ldrb    w5, [x4], #1
    strb    w5, [x3], #1
    subs    x2, x2, #1
    b.ne    12b
    ret
5:  add     w3, w3, w2
    add     w4, w4, w2
    subs    x2, x2, #32
    b.lo    7f
6:  ldp     q0, q1, [x4, #-32]!
    stp     q0, q1, [x3, #-32]!
    subs    x2, x2, #32
    b.hs    6b
7:  adds    x2, x2, #24
    b.lo    9f
8:  ldr     x5, [x4, #-8]!
    str     x5, [x3, #-8]!
    subs    x2, x2, #8
    b.hs    8b
9:  adds    x2, x2, #8
    b.eq    11f
10: ldrb    w5, [x4, #-1]!
    strb    w5, [x3, #-1]!
    subs    x2, x2, #1
    b.ne    10b
11: ret

    .globl memset
    .type memset, %function
memset:
    mov     w2, w2
    mov     w3, w0
    dup     v0.16b, w1
    subs    x2, x2, #32
    b.lo    2f
1:  stp     q0, q0, [x3], #32
    subs    x2, x2, #32
    b.hs    1b
2:  adds    x2, x2, #24
    b.lo    4f
3:  str     d0, [x3], #8
    subs    x2, x2, #8
    b.hs    3b
4:  adds    x2, x2, #8
    b.eq    6f
5:  strb    w1, [x3], #1
    subs    x2, x2, #1
    b.ne    5b
6:  ret

    .globl memcmp
    .type memcmp, %function
memcmp:
    mov     w2, w2
    mov     w3, w0
    mov     w4, w1
    mov     w0, #0
    subs    x2, x2, #8
    b.lo    2f
1:  ldr     x5, [x3], #8
    ldr     x6, [x4], #8
    cmp     x5, x6
    b.ne    5f
    subs    x2, x2, #8
    b.hs    1b
2:  adds    x2, x2, #8
    b.eq    4f
3:  ldrb    w5, [x3], #1
    ldrb    w6, [x4], #1
    subs    w0, w5, w6
    b.ne    4f
    subs    x2, x2, #1
    b.ne    3b
4:  ret
5:  rev     x5, x5
    rev     x6, x6
    eor     x7, x5, x6
    clz     x7, x7
    and     x7, x7, #~7
    lsl     x5, x5, x7
    lsl     x6, x6, x7
    lsr     x5, x5, #56
    lsr     x6, x6, #56
    sub     w0, w5, w6
    ret

    .globl on_exit
    .globl atexit
    .type on_exit, %function
    .type atexit, %function
on_exit:
atexit:
    mov     w0, #0
    ret

    .globl sqrtf
    .type sqrtf, %function
sqrtf:
    fsqrt   s0, s0
    ret
