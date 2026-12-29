// Raw host syscall trampoline.
// Seccomp-BPF allows any syscall whose PC/RIP falls within
// [smtrt_raw_syscall_begin, smtrt_raw_syscall_end].

.text
.global smtrt_raw_syscall
.global smtrt_raw_syscall_begin
.global smtrt_raw_syscall_end

#if defined(__x86_64__)
.type smtrt_raw_syscall, @function
smtrt_raw_syscall:
    // System V AMD64 ABI args:
    //   rdi = nr, rsi = a0, rdx = a1, rcx = a2, r8 = a3, r9 = a4, [rsp+8] = a5
    // Linux x86_64 syscall ABI:
    //   rax = nr, rdi = a0, rsi = a1, rdx = a2, r10 = a3, r8 = a4, r9 = a5
    movq %rdi, %rax
    movq %rsi, %rdi
    movq %rdx, %rsi
    movq %rcx, %rdx
    movq %r8,  %r10
    movq %r9,  %r8
    movq 8(%rsp), %r9
smtrt_raw_syscall_begin:
    syscall
smtrt_raw_syscall_end:
    ret
.size smtrt_raw_syscall, .-smtrt_raw_syscall

#elif defined(__aarch64__)
.type smtrt_raw_syscall, @function
smtrt_raw_syscall:
    // AAPCS64 args:
    //   x0 = nr, x1 = a0, x2 = a1, x3 = a2, x4 = a3, x5 = a4, x6 = a5
    // Linux arm64 syscall ABI:
    //   x8 = nr, x0 = a0, x1 = a1, x2 = a2, x3 = a3, x4 = a4, x5 = a5
    mov x8, x0
    mov x0, x1
    mov x1, x2
    mov x2, x3
    mov x3, x4
    mov x4, x5
    mov x5, x6
smtrt_raw_syscall_begin:
    svc #0
smtrt_raw_syscall_end:
    ret
.size smtrt_raw_syscall, .-smtrt_raw_syscall

#else
#error "Unsupported architecture for smtrt_raw_syscall"
#endif

.section .note.GNU-stack,"",@progbits
