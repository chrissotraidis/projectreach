// port/halo2/h2_runtime.s: entering Halo 2 AOT-translated guest code and
// indirect dispatch (guest code PCs + synthetic host COM callback IDs).
//
// Guest code runs with x28 = h2_guest_base (4 GiB-aligned reservation) and
// uses x27 as scratch. Both are callee-saved on Apple ARM64.

    .text
    .p2align 2

// uint64_t h2_call(uint32_t fn, uint64_t a0..a5)
    .globl _h2_call
_h2_call:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    stp     x27, x28, [sp, #16]
    adrp    x28, _h2_guest_base@PAGE
    ldr     x28, [x28, _h2_guest_base@PAGEOFF]
    mov     w27, w0
    mov     x0, x1
    mov     x1, x2
    mov     x2, x3
    mov     x3, x4
    mov     x4, x5
    mov     x5, x6
    bl      _h2_dispatch
    ldp     x27, x28, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret

// uint64_t h2_call_on(uintptr_t stack_top, uint32_t fn, uint64_t a0..a3)
    .globl _h2_call_on
_h2_call_on:
    stp     x29, x30, [sp, #-48]!
    mov     x29, sp
    stp     x27, x28, [sp, #16]
    str     x19, [sp, #32]
    mov     x19, sp
    mov     sp, x0
    adrp    x28, _h2_guest_base@PAGE
    ldr     x28, [x28, _h2_guest_base@PAGEOFF]
    mov     w27, w1
    mov     x0, x2
    mov     x1, x3
    mov     x2, x4
    mov     x3, x5
    bl      _h2_dispatch
    mov     sp, x19
    ldr     x19, [sp, #32]
    ldp     x27, x28, [sp, #16]
    ldp     x29, x30, [sp], #48
    ret

// Dispatch guest PC in w27:
//   - If w27 in [0x1e000000, 0x1e001000): synthetic host callback ID (COM vtable slots)
//     index = (w27 - 0x1e000000) >> 2; branch to _h2_host_callbacks[index].
//   - Otherwise: look up translated code in _h2_guest_dispatch (emitted by translate.py).
    .globl _h2_dispatch
_h2_dispatch:
    movz    w16, #0x1e00, lsl #16
    sub     w17, w27, w16
    cmp     w17, #0x1000
    b.hs    1f
    lsr     w17, w17, #2
    adrp    x16, _h2_host_callbacks@PAGE
    add     x16, x16, _h2_host_callbacks@PAGEOFF
    ldr     x16, [x16, x17, lsl #3]
    cbz     x16, 2f
    br      x16
1:
    b       _h2_guest_dispatch
2:
    brk     #0x2001

// Native Apple ARM64 memory helpers for Halo 2 guest code (called with x28 = h2_guest_base).
// Replaces translated byte/32-byte loops in h2_memory.s with Apple's Silicon-tuned
// _memmove / _memset / _memcmp (preserving callee-saved x27/x28 and returning zero-extended w0).

    .globl _h2_guest_memmove
    .p2align 2
_h2_guest_memmove:
    cbz     w2, 1f
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    add     x1, x28, w1, uxtw
    mov     w2, w2
    bl      _memmove
    mov     w0, w0
    ldp     x29, x30, [sp], #16
    ret
1:
    mov     w0, w0
    ret

    .globl _h2_guest_memset
    .p2align 2
_h2_guest_memset:
    cbz     w2, 1f
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    mov     w1, w1
    mov     w2, w2
    bl      _memset
    mov     w0, w0
    ldp     x29, x30, [sp], #16
    ret
1:
    mov     w0, w0
    ret

    .globl _h2_guest_memcmp
    .p2align 2
_h2_guest_memcmp:
    cbz     w2, 1f
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    add     x1, x28, w1, uxtw
    mov     w2, w2
    bl      _memcmp
    ldp     x29, x30, [sp], #16
    ret
1:
    mov     w0, #0
    ret

    .globl _h2_guest_strlen
    .p2align 2
_h2_guest_strlen:
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    bl      _strlen
    mov     w0, w0
    ldp     x29, x30, [sp], #16
    ret

    .globl _h2_guest_strcpy
    .p2align 2
_h2_guest_strcpy:
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    add     x1, x28, w1, uxtw
    bl      _strcpy
    mov     w0, w0
    ldp     x29, x30, [sp], #16
    ret

    .globl _h2_guest_strncpy
    .p2align 2
_h2_guest_strncpy:
    cbz     w2, 1f
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    add     x1, x28, w1, uxtw
    mov     w2, w2
    bl      _strncpy
    mov     w0, w0
    ldp     x29, x30, [sp], #16
    ret
1:
    mov     w0, w0
    ret

    .globl _h2_guest_strcmp
    .p2align 2
_h2_guest_strcmp:
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    add     x1, x28, w1, uxtw
    bl      _strcmp
    ldp     x29, x30, [sp], #16
    ret

    .globl _h2_guest_strncmp
    .p2align 2
_h2_guest_strncmp:
    cbz     w2, 1f
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    add     x1, x28, w1, uxtw
    mov     w2, w2
    bl      _strncmp
    ldp     x29, x30, [sp], #16
    ret
1:
    mov     w0, #0
    ret

    .globl _h2_guest_strchr
    .p2align 2
_h2_guest_strchr:
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    add     x0, x28, w0, uxtw
    mov     w1, w1
    bl      _strchr
    mov     w0, w0
    ldp     x29, x30, [sp], #16
    ret
