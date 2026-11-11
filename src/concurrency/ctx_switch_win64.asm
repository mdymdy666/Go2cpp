; =============================================================================
; ctx_switch_win64.asm -- Windows x64 user-mode stack switching (MASM).
;
; NOTE: this file is pure ASCII on purpose. ml64 (MASM) reads sources with the
; ANSI code page; a BOM-less UTF-8 comment containing Chinese would be parsed
; as GBK and can swallow the following declarations (observed: every symbol
; reported C2039). Keep all comments English.
;
; Design source: Go 1.4 src/runtime/asm_amd64.s
;   runtime.gosave (:128)   MOVQ to store SP/PC, then RET
;   runtime.gogo   (:143)   MOVQ gobuf_sp(BX), SP then JMP BX
; Neither primitive depends on any thread-bound OS state, which is why a G can
; migrate between M's. The same property is what the native Fiber API cannot
; offer: SwitchToFiber silently no-ops when the target belongs to another
; thread.
;
; What this file adds on top of gosave/gogo (all of it is required on Windows):
;   1. non-volatile GPR  : RBX RBP RDI RSI R12 R13 R14 R15
;   2. non-volatile XMM  : XMM6 .. XMM15 (Windows x64 ABI; MSVC keeps float
;                          locals there, so not saving them breaks silently)
;   3. TEB stack fields  : StackBase gs:[08h], StackLimit gs:[10h],
;                          DeallocationStack gs:[1478h]. Without patching them
;                          the SEH unwinder rejects the fiber stack and an
;                          in-fiber C++ throw becomes 0xC0000005.
;                          The three values travel *inside the frame*, so the
;                          restore is unconditional and perfectly symmetric:
;                          the walker always pops them and writes them back.
;   4. software stackguard: Windows never reports STATUS_STACK_OVERFLOW for a
;                          user-allocated stack (VEH is not entered, PAGE_GUARD
;                          yields a plain AV). The switch path therefore
;                          validates the incoming RSP against the frame's own
;                          [lo, hi) bounds and traps via INT3.
;
; Frame layout (offsets from new_sp, which is 16-byte aligned):
;   +0   .. +7   IN_CTX      callee-written: frame pointer of the switcher
;   +8   .. +15  IN_DATA     callee-written: payload pointer for the target
;   +16  .. +23  OUT         own: where to store the incoming Transfer
;                            (0 == this context has never run: first entry)
;   +24  .. +31  LO          lowest usable address (TEB.StackLimit)
;   +32  .. +39  HI          stack top, exclusive (TEB.StackBase)
;   +40  .. +47  TEB_BASE    value to install into gs:[08h] while running here
;   +48  .. +55  TEB_LIMIT   value to install into gs:[10h]
;   +56  .. +63  TEB_DEALLOC value to install into gs:[1478h]
;   +64  .. +71  ENTRY       entry thunk, used only by the first-entry shim
;   +72  .. +79  reserved
;   +80  .. +239 XMM6 .. XMM15                      (10 * 16 bytes)
;   +240 .. +295 R15 R14 R13 R12 RSI RDI RBP RBX    (8 * 8 bytes)
;   +296 .. +327 switch arguments (OUT DATA NEW_SP SAVE_SP), transient
;   +328 .. +335 RET         resume address (call site) or entry shim
;   total frame: 384 bytes; after RET, RSP == new_sp + 344 (RSP % 16 == 8,
;   the normal "called" state), leaving 40 bytes of shadow space below the
;   stack top.
;
; Invariant: the save and restore sequences are strictly symmetric. ctx_make
; hand-builds exactly the frame that "save" would have produced, so the first
; entry and every resume take the identical restore path.
; =============================================================================

option casemap:none

EXTERN go2cpp_ctx_entry:PROC

PUBLIC go2cpp_ctx_jump
PUBLIC go2cpp_ctx_make

CTX_IN_CTX      EQU 0
CTX_IN_DATA     EQU 8
CTX_OUT         EQU 16
CTX_LO          EQU 24
CTX_HI          EQU 32
CTX_TEB_BASE    EQU 40
CTX_TEB_LIMIT   EQU 48
CTX_TEB_DEALLOC EQU 56
CTX_ENTRY       EQU 64
CTX_XMM         EQU 80
CTX_GPR         EQU 240
CTX_OUT_ARG     EQU 296
CTX_DATA_ARG    EQU 304
CTX_NEW_SP_ARG  EQU 312
CTX_SAVE_SP_ARG EQU 320
CTX_RET         EQU 336
CTX_FRAME       EQU 384
CTX_SHADOW      EQU 40
; Upper bound on the distance kept between the incoming RSP and the stack
; limit. The effective guard is min(CTX_GUARD, (hi-lo)/8): 8 KiB is enough for
; one entry frame plus the diagnostic path on a normal stack, while an 8 KiB
; fixed floor would reject legitimate yields on the 32 KiB minimum stack.
CTX_GUARD       EQU 8192

.code

; -----------------------------------------------------------------------------
; void go2cpp_ctx_jump(void** save_sp, void* new_sp, const void* data,
;                      void* out)
;   RCX = save_sp, RDX = new_sp, R8 = data, R9 = out (Transfer*, 16 bytes)
;
; step1. push the 8 non-volatile GPRs, the 10 non-volatile XMMs and the four
;        switch arguments; the resulting RSP is this context's frame pointer
;        and therefore its Context handle.
; step2. publish (this frame, data) into the target frame, so the target reads
;        them out of *its own* frame after the switch -- no TLS, no shared
;        mutable slot, safe across threads.
; step3. capture the three TEB stack fields into this frame.
; step4. *save_sp = RSP; RSP = new_sp.
; step5. validate RSP against the target frame's bounds (software stackguard),
;        then install the target's TEB stack fields.
; step6. restore XMM/GPR in the exact reverse order and RET. A context that has
;        already run returns to its call site; a fresh one lands in
;        go2cpp_ctx_entry with (frame, data, caller) in RCX/RDX/R8.
;
; No .pdata is emitted on purpose: the routine is a pure leaf as far as the
; unwinder is concerned (it only moves registers and stack). A walk passing
; through it treats it as a leaf frame, which is correct.
; -----------------------------------------------------------------------------
option prologue:none
option epilogue:none

go2cpp_ctx_jump PROC
    push    rcx                        ; +328 SAVE_SP
    push    rdx                        ; +320 NEW_SP
    push    r8                         ; +312 DATA
    push    r9                         ; +304 OUT
    push    rbx                        ; +296
    push    rbp                        ; +288
    push    rdi                        ; +280
    push    rsi                        ; +272
    push    r12                        ; +264
    push    r13                        ; +256
    push    r14                        ; +248
    push    r15                        ; +240
    sub     rsp, 160                   ; XMM area
    movups  xmmword ptr [rsp + 0],   xmm6
    movups  xmmword ptr [rsp + 16],  xmm7
    movups  xmmword ptr [rsp + 32],  xmm8
    movups  xmmword ptr [rsp + 48],  xmm9
    movups  xmmword ptr [rsp + 64],  xmm10
    movups  xmmword ptr [rsp + 80],  xmm11
    movups  xmmword ptr [rsp + 96],  xmm12
    movups  xmmword ptr [rsp + 112], xmm13
    movups  xmmword ptr [rsp + 128], xmm14
    movups  xmmword ptr [rsp + 144], xmm15
    sub     rsp, 80                    ; metadata area -- RSP is now the frame

    ; step2: the target reads its Transfers out of its own frame, so a context
    ; may be resumed by any thread.
    mov     qword ptr [rdx + CTX_IN_CTX], rsp
    mov     qword ptr [rdx + CTX_IN_DATA], r8
    mov     qword ptr [rsp + CTX_OUT], r9

    ; step3: while this context is on the CPU its TEB fields are the live ones,
    ; so they double as this context's own stack bounds. Writing LO/HI here is
    ; mandatory: the frame being built now is what a later switch *back* into
    ; this context will validate, and a fresh frame starts on stack memory that
    ; still holds the caller's garbage.
    mov     rax, qword ptr gs:[010h]
    mov     qword ptr [rsp + CTX_LO], rax
    mov     qword ptr [rsp + CTX_TEB_LIMIT], rax
    mov     rax, qword ptr gs:[08h]
    mov     qword ptr [rsp + CTX_HI], rax
    mov     qword ptr [rsp + CTX_TEB_BASE], rax
    mov     rax, qword ptr gs:[01478h]
    mov     qword ptr [rsp + CTX_TEB_DEALLOC], rax

    ; step4: validate the target frame BEFORE touching RSP. RDX is the target
    ; frame address, so [rdx+off] needs no stack switch at all. Validating
    ; after `mov rsp,rdx` was wrong: the very first load [rsp+CTX_LO] would
    ; fault on an unmapped/deallocated frame, and by then RSP already points
    ; into the bad stack, so the software guard could never run and the
    ; failure degraded to a context-free AV.
    ;
    ; R11 holds save_sp because R10/RAX/RCX are used as temporaries here.
    ; A rejected target leaves *save_sp untouched and RSP unchanged.
    mov     r11, rcx
    mov     r10, qword ptr [rdx + CTX_LO]
    mov     rcx, qword ptr [rdx + CTX_HI]
    cmp     r10, rcx
    jae     ctx_stackguard_fail
    cmp     rdx, rcx
    jae     ctx_stackguard_fail
    cmp     rdx, r10
    jb      ctx_stackguard_fail
    ; Guard shrinks with the stack: min(CTX_GUARD, (hi-lo)/8). A fixed 8 KiB
    ; on the 32 KiB minimum stack ate 25% of it, so a *legitimate* yield after
    ; using 24 KiB was rejected with INT3.
    mov     rax, rcx
    sub     rax, r10
    shr     rax, 3
    cmp     rax, CTX_GUARD
    jbe     ctx_guard_ready
    mov     rax, CTX_GUARD
ctx_guard_ready:
    add     rax, r10
    cmp     rdx, rax
    jb      ctx_stackguard_fail

    ; step5: publish this frame and switch stacks.
    mov     qword ptr [r11], rsp
    mov     rsp, rdx

    ; step6: install the target's TEB stack fields. Strictly symmetric with
    ; step3 -- every path that leaves this context has stored its own three
    ; values in its own frame, so every path that enters restores them.
    mov     rax, qword ptr [rsp + CTX_TEB_BASE]
    mov     qword ptr gs:[08h], rax
    mov     rax, qword ptr [rsp + CTX_TEB_LIMIT]
    mov     qword ptr gs:[010h], rax
    mov     rax, qword ptr [rsp + CTX_TEB_DEALLOC]
    mov     qword ptr gs:[01478h], rax

    ; step6 (RSP is the frame base here, so step over the metadata block
    ; before reading the XMM area -- the save side ran with RSP = frame + 80)
    add     rsp, CTX_XMM
    movups  xmm6,  xmmword ptr [rsp + 0]
    movups  xmm7,  xmmword ptr [rsp + 16]
    movups  xmm8,  xmmword ptr [rsp + 32]
    movups  xmm9,  xmmword ptr [rsp + 48]
    movups  xmm10, xmmword ptr [rsp + 64]
    movups  xmm11, xmmword ptr [rsp + 80]
    movups  xmm12, xmmword ptr [rsp + 96]
    movups  xmm13, xmmword ptr [rsp + 112]
    movups  xmm14, xmmword ptr [rsp + 128]
    movups  xmm15, xmmword ptr [rsp + 144]
    add     rsp, 160

    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rsi
    pop     rdi
    pop     rbp
    pop     rbx
    add     rsp, 32                    ; skip OUT DATA NEW_SP SAVE_SP

    mov     r10, qword ptr [rsp - (CTX_RET - CTX_OUT)]
    test    r10, r10
    jz      ctx_first_entry

    ; resume: hand back Transfer{saved_context, data} through *out
    mov     rcx, qword ptr [rsp - (CTX_RET - CTX_IN_CTX)]
    mov     rdx, qword ptr [rsp - (CTX_RET - CTX_IN_DATA)]
    mov     qword ptr [r10], rcx
    mov     qword ptr [r10 + 8], rdx
    ret

ctx_first_entry:
    ; first activation: (frame, data, caller) in RCX/RDX/R8
    mov     rcx, rsp
    mov     rdx, qword ptr [rsp - (CTX_RET - CTX_IN_DATA)]
    mov     r8,  qword ptr [rsp - (CTX_RET - CTX_IN_CTX)]
    ret

ctx_stackguard_fail:
    ; No usable stack to call a reporting routine: the frame we just switched
    ; to is already at or below its own guard. INT3 gives a VEH/debugger a
    ; precise location; UD2 makes the failure unconditional if INT3 is
    ; continued, so a broken stack can never resume execution.
    int     3
    ud2
go2cpp_ctx_jump ENDP

; -----------------------------------------------------------------------------
; void* go2cpp_ctx_make(void* stack_top, void* entry, void* stack_lo,
;                       void* stack_hi, void* dealloc)
;   RCX = stack_top (16-byte aligned, high end), RDX = entry, R8 = stack_lo,
;   R9 = stack_hi, [rsp+28h] = dealloc.  Returns RAX = new_sp.
;
; step1. new_sp = stack_top - 384 so the frame ends exactly at stack_top and
;        first entry starts with RSP % 16 == 8.
; step2. zero the XMM/GPR slots (no stale data leaks into the new context).
; step3. fill the metadata: bounds, TEB values, entry thunk, OUT = 0.
; step4. RET address = go2cpp_ctx_entry; the restore path reaches it exactly
;        like a resume, there is no special case.
;
; Only RAX/RCX/RDX/R8/R9/R10/R11 and XMM0 are touched -- all volatile.
; -----------------------------------------------------------------------------
go2cpp_ctx_make PROC
    mov     r11, qword ptr [rsp + 28h]     ; dealloc (5th argument)
    lea     rax, [rcx - CTX_FRAME]         ; RAX = new_sp
    xorps   xmm0, xmm0
    movups  xmmword ptr [rax + 80],  xmm0
    movups  xmmword ptr [rax + 96],  xmm0
    movups  xmmword ptr [rax + 112], xmm0
    movups  xmmword ptr [rax + 128], xmm0
    movups  xmmword ptr [rax + 144], xmm0
    movups  xmmword ptr [rax + 160], xmm0
    movups  xmmword ptr [rax + 176], xmm0
    movups  xmmword ptr [rax + 192], xmm0
    movups  xmmword ptr [rax + 208], xmm0
    movups  xmmword ptr [rax + 224], xmm0

    mov     qword ptr [rax + 240], 0
    mov     qword ptr [rax + 248], 0
    mov     qword ptr [rax + 256], 0
    mov     qword ptr [rax + 264], 0
    mov     qword ptr [rax + 272], 0
    mov     qword ptr [rax + 280], 0
    mov     qword ptr [rax + 288], 0
    mov     qword ptr [rax + 296], 0

    mov     qword ptr [rax + CTX_IN_CTX], 0
    mov     qword ptr [rax + CTX_IN_DATA], 0
    mov     qword ptr [rax + CTX_OUT], 0        ; 0 == first entry
    mov     qword ptr [rax + CTX_LO], r8
    mov     qword ptr [rax + CTX_HI], r9
    mov     qword ptr [rax + CTX_TEB_BASE], r9
    mov     qword ptr [rax + CTX_TEB_LIMIT], r8
    mov     qword ptr [rax + CTX_TEB_DEALLOC], r11
    mov     qword ptr [rax + CTX_ENTRY], rdx
    mov     qword ptr [rax + 72], 0

    lea     r10, go2cpp_ctx_entry
    mov     qword ptr [rax + CTX_RET], r10

    ret
go2cpp_ctx_make ENDP

option prologue:prologuedef
option epilogue:epiloguedef

END
