/* Tiny standalone static guest ELF binary for 1B (ELF Load) & 1D (Guest Jump) probes.
 * Zero libc / dynamic linker dependencies so 1A-1D work on a fresh install with NO 2.3 GB rootfs.
 * Exercises: SYS_getuid (trapped by smtrt seccomp -> returns 0), SYS_write, SYS_exit_group.
 */
.text
.global _start
_start:
#if defined(__aarch64__)
    /* Call getuid() -> trapped by smtrt seccomp, returns virtual uid 0 */
    mov x8, #174          /* __NR_getuid */
    svc #0
    /* If uid == 0, print "STAGE_1D_OK uid=0\n", else "STAGE_1D_BAD\n" */
    cbnz x0, .Lbad
    mov x0, #1            /* fd = stdout */
    adr x1, msg_ok
    mov x2, #(msg_ok_end - msg_ok)
    mov x8, #64           /* __NR_write */
    svc #0
    mov x0, #0            /* status = 0 */
    mov x8, #94           /* __NR_exit_group */
    svc #0
.Lbad:
    mov x0, #1
    adr x1, msg_bad
    mov x2, #(msg_bad_end - msg_bad)
    mov x8, #64
    svc #0
    mov x0, #2
    mov x8, #94
    svc #0
#elif defined(__x86_64__)
    mov $102, %rax        /* __NR_getuid */
    syscall
    test %rax, %rax
    jnz .Lbad
    mov $1, %rdi
    lea msg_ok(%rip), %rsi
    mov $(msg_ok_end - msg_ok), %rdx
    mov $1, %rax          /* __NR_write */
    syscall
    xor %rdi, %rdi
    mov $231, %rax        /* __NR_exit_group */
    syscall
.Lbad:
    mov $1, %rdi
    lea msg_bad(%rip), %rsi
    mov $(msg_bad_end - msg_bad), %rdx
    mov $1, %rax
    syscall
    mov $2, %rdi
    mov $231, %rax
    syscall
#else
#error "Unsupported arch"
#endif

.align 2
msg_ok:
    .ascii "STAGE_1D_OK uid=0\n"
msg_ok_end:
msg_bad:
    .ascii "STAGE_1D_BAD_UID\n"
msg_bad_end:
