#if defined(__aarch64__)
#if defined(__APPLE__)
#define ARK_SYM(name) _##name
#else
#define ARK_SYM(name) name
#endif

.text
.p2align 2
.globl ARK_SYM(ark_vcall_thunks_begin)
#if !defined(__APPLE__)
.hidden ARK_SYM(ark_vcall_thunks_begin)
.hidden ARK_SYM(ark_vcall_route)
#endif
ARK_SYM(ark_vcall_thunks_begin):
.set slot, 0
.rept 256
    hint #34 // BTI c
    mov x17, #slot
    b Lark_vcall_route_entry
    .set slot, slot + 1
.endr

Lark_vcall_route_entry:
.cfi_startproc
    // ArkVCallFrame occupies the first 184 bytes. Keep SIMD upper lanes private.
    sub sp, sp, #336
.cfi_def_cfa_offset 336
    stp x29, x30, [sp, #320]
.cfi_offset 29, -16
.cfi_offset 30, -8
    add x29, sp, #320
.cfi_def_cfa x29, 16
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp d0, d1, [sp, #64]
    stp d2, d3, [sp, #80]
    stp d4, d5, [sp, #96]
    stp d6, d7, [sp, #112]
    stp q0, q1, [sp, #192]
    stp q2, q3, [sp, #224]
    stp q4, q5, [sp, #256]
    stp q6, q7, [sp, #288]
    str x8, [sp, #128]
    stp xzr, xzr, [sp, #136]
    stp xzr, xzr, [sp, #152]
    stp xzr, xzr, [sp, #168]
    mov x1, x17
    mov x2, sp
    bl ARK_SYM(ark_vcall_route)
    mov x16, x0
    cbnz x16, Lark_vcall_forward

    ldp x0, x1, [sp, #136]
    ldp d0, d1, [sp, #152]
    ldp d2, d3, [sp, #168]
    b Lark_vcall_restore

Lark_vcall_forward:
    ldp x0, x1, [sp, #0]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp q0, q1, [sp, #192]
    ldp q2, q3, [sp, #224]
    ldp q4, q5, [sp, #256]
    ldp q6, q7, [sp, #288]
    // The callback can replace each low lane through the public frame.
    ldp x14, x15, [sp, #64]
    ins v0.d[0], x14
    ins v1.d[0], x15
    ldp x14, x15, [sp, #80]
    ins v2.d[0], x14
    ins v3.d[0], x15
    ldp x14, x15, [sp, #96]
    ins v4.d[0], x14
    ins v5.d[0], x15
    ldp x14, x15, [sp, #112]
    ins v6.d[0], x14
    ins v7.d[0], x15
    ldr x8, [sp, #128]

Lark_vcall_restore:
.cfi_def_cfa sp, 336
    ldp x29, x30, [sp, #320]
.cfi_restore 29
.cfi_restore 30
    add sp, sp, #336
.cfi_def_cfa_offset 0
    cbz x16, Lark_vcall_return
    br x16
Lark_vcall_return:
    ret
.cfi_endproc

// Called only for typed signatures that have no stack-passed arguments.
// x0 = original function, x1 = the route entry's ArkVCallFrame.
.p2align 2
.globl ARK_SYM(ark_vcall_invoke_original)
#if !defined(__APPLE__)
.hidden ARK_SYM(ark_vcall_invoke_original)
#endif
ARK_SYM(ark_vcall_invoke_original):
.cfi_startproc
    hint #34
    stp x29, x30, [sp, #-32]!
.cfi_def_cfa_offset 32
.cfi_offset 29, -32
.cfi_offset 30, -24
    str x19, [sp, #16]
.cfi_offset 19, -16
    mov x29, sp
.cfi_def_cfa x29, 32
    mov x16, x0
    mov x19, x1
    ldp x0, x1, [x19, #0]
    ldp x2, x3, [x19, #16]
    ldp x4, x5, [x19, #32]
    ldp x6, x7, [x19, #48]
    ldp d0, d1, [x19, #64]
    ldp d2, d3, [x19, #80]
    ldp d4, d5, [x19, #96]
    ldp d6, d7, [x19, #112]
    ldr x8, [x19, #128]
    blr x16
    stp x0, x1, [x19, #136]
    stp d0, d1, [x19, #152]
    stp d2, d3, [x19, #168]
    ldr x19, [sp, #16]
.cfi_restore 19
.cfi_def_cfa sp, 32
    ldp x29, x30, [sp], #32
.cfi_restore 29
.cfi_restore 30
.cfi_def_cfa_offset 0
    ret
.cfi_endproc

#if !defined(__APPLE__)
.section .note.GNU-stack,"",%progbits
#endif
#endif
