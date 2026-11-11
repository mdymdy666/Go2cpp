/*
 * Go2Cpp x86_64 context backend.
 *
 * The register layout and first-entry convention are derived from the
 * Apache-2.0 licensed coost/TBOX context implementation and the classical
 * x86_64 fcontext layout.  This file intentionally exposes only the
 * Go2Cpp-prefixed ABI declared in detail/context_backend.hpp.
 *
 * The C++ FiberStack allocator supplies a page-aligned mmap region with a
 * PROT_NONE guard page. This assembly only switches registers and stack
 * pointers; allocation, guard protection, caching and lifetime stay in C++.
 */

#if defined(__linux__) && defined(__x86_64__)

    .text
    .globl go2cpp_context_make
    .type go2cpp_context_make,@function
go2cpp_context_make:
    # rdi = stack bottom, rsi = stack size, rdx = entry function.
    # 失败时返回空句柄（契约见 detail/context_backend.hpp）：上层据此把
    # Fiber 创建转成 Failed，而不是带着 rsp=0 去 resume。
    cmpq $512, %rsi            # 72 字节帧 + 16 对齐余量 + 入口调用余量
    jb .Lgo2cpp_make_fail
    leaq (%rdi,%rsi), %r8      # r8 = stack top（保留 rdi 供越界校验）
    movq %r8, %rax
    andq $-16, %rax
    subq $72, %rax
    cmpq %rdi, %rax            # 对齐后的帧底不得低于栈底
    jb .Lgo2cpp_make_fail

    movq %rdx, 48(%rax)        # rbx 槽 = entry（新布局 rbx 在 +48）
    leaq go2cpp_context_entry(%rip), %rcx
    movq %rcx, 64(%rax)        # 返回地址槽 = 入口 trampoline
    leaq go2cpp_context_end(%rip), %rcx
    movq %rcx, 56(%rax)        # rbp 槽 = entry 返回后的兜底落点
    stmxcsr 0(%rax)            # 新上下文继承创建者的浮点控制环境
    fnstcw 8(%rax)
    ret

.Lgo2cpp_make_fail:
    xorl %eax, %eax
    ret

go2cpp_context_entry:
    # The context pointer is still in rax. SysV passes Transfer as
    # (context=rdi, data=rsi).
    movq %rax, %rdi
    pushq %rbp
    jmp *%rbx

go2cpp_context_end:
    # An entry function must return to JumpContext. Treat a violation as a
    # process exit instead of returning through an arbitrary stack address.
    xorl %edi, %edi
    call _exit@PLT
    ud2

    .size go2cpp_context_make,.-go2cpp_context_make

    .globl go2cpp_context_jump
    .type go2cpp_context_jump,@function
go2cpp_context_jump:
    # rdi = target context, rsi = data. Save the current callee-saved state.
    pushq %rbp
    pushq %rbx
    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12                 # RSP = R - 48
    subq $16, %rsp             # RSP = R - 64：MXCSR + x87 CW
    stmxcsr 0(%rsp)
    fnstcw 8(%rsp)
    movq %rsp, %rax            # 本上下文句柄 = 本帧底
    movq %rdi, %rsp            # 切到目标帧

    ldmxcsr 0(%rsp)
    fldcw 8(%rsp)
    addq $16, %rsp             # 跳过浮点控制槽 -> r12 槽
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    popq %rbx
    popq %rbp
    popq %r8                   # 返回地址 / 入口 trampoline

    # Return Transfer{saved_context, data} in rax/rdx.
    movq %rsi, %rdx
    jmp *%r8

    .size go2cpp_context_jump,.-go2cpp_context_jump

#else
    /* The target is only compiled on Linux x86_64. */
#endif

#if defined(__ELF__)
    .section .note.GNU-stack,"",@progbits
#endif
