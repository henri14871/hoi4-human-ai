// Hand-written stubs for the macOS build (x86-64, System V calling convention).
// Counterpart of native/src/asm.asm.
.intel_syntax noprefix
.text

// ---------------------------------------------------------------------------
// HaiThunk: shared body for every hooked AI-module vtable slot and call site.
//   Entered from a per-hook stub with r10 = HookCtx* (first field = original fn).
//   Preserves the six integer and eight float argument registers across
//   HaiShouldRun(self, ctx, arg2), then either tail-jumps to the original or
//   returns 0 without running it.
// Entry: rsp = 8 mod 16. push rbp makes it 0 mod 16; the frame is a multiple of 16.
// ---------------------------------------------------------------------------
.globl _HaiThunk
.p2align 4
_HaiThunk:
    push    rbp
    mov     rbp, rsp
    sub     rsp, 0xC0
    mov     [rsp+0x00], rdi
    mov     [rsp+0x08], rsi
    mov     [rsp+0x10], rdx
    mov     [rsp+0x18], rcx
    mov     [rsp+0x20], r8
    mov     [rsp+0x28], r9
    mov     [rsp+0x30], r10
    mov     [rsp+0x38], rax
    movups  [rsp+0x40], xmm0
    movups  [rsp+0x50], xmm1
    movups  [rsp+0x60], xmm2
    movups  [rsp+0x70], xmm3
    movups  [rsp+0x80], xmm4
    movups  [rsp+0x90], xmm5
    movups  [rsp+0xA0], xmm6
    movups  [rsp+0xB0], xmm7

    mov     rdx, rsi                // HaiShouldRun(self = rdi, ctx = r10, arg2 = rsi)
    mov     rsi, r10
    call    _HaiShouldRun
    movzx   r11d, al

    mov     rdi, [rsp+0x00]
    mov     rsi, [rsp+0x08]
    mov     rdx, [rsp+0x10]
    mov     rcx, [rsp+0x18]
    mov     r8,  [rsp+0x20]
    mov     r9,  [rsp+0x28]
    mov     r10, [rsp+0x30]
    mov     rax, [rsp+0x38]
    movups  xmm0, [rsp+0x40]
    movups  xmm1, [rsp+0x50]
    movups  xmm2, [rsp+0x60]
    movups  xmm3, [rsp+0x70]
    movups  xmm4, [rsp+0x80]
    movups  xmm5, [rsp+0x90]
    movups  xmm6, [rsp+0xA0]
    movups  xmm7, [rsp+0xB0]
    mov     rsp, rbp
    pop     rbp

    test    r11d, r11d
    jz      1f
    jmp     qword ptr [r10]         // run the game's original
1:
    xor     eax, eax
    ret

// ---------------------------------------------------------------------------
// HaiDbThunk: AI database loader hook. Entered from a stub with r10 = DbHook*;
// LoadFiles(db = rdi, path = rsi) becomes HaiDbLoad(db, path, hook).
// ---------------------------------------------------------------------------
.globl _HaiDbThunk
.p2align 4
_HaiDbThunk:
    mov     rdx, r10
    jmp     _HaiDbLoad
