/* Tiny standalone PIE guest ELF binary for L2 (linker64 Only, ZERO DT_NEEDED .so libs).
 * Linked with -nostdlib -pie -Wl,--dynamic-linker=/system/bin/linker64 so it isolates
 * linker64 startup + relocations without loading libc.so or Scudo.
 */
.text
.global _start
_start:
#if defined(__aarch64__)
    mov x8, #174          /* __NR_getuid */
    svc #0
    cbnz x0, .Lbad
    mov x0, #1
    adr x1, msg_ok
    mov x2, #(msg_ok_end - msg_ok)
    mov x8, #64           /* __NR_write */
    svc #0
    mov x0, #0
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
    mov $102, %rax
    syscall
    test %rax, %rax
    jnz .Lbad
    mov $1, %rdi
    lea msg_ok(%rip), %rsi
    mov $(msg_ok_end - msg_ok), %rdx
    mov $1, %rax
    syscall
    xor %rdi, %rdi
    mov $231, %rax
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
    .ascii "L2_LINKER_ONLY_OK uid=0\n"
msg_ok_end:
msg_bad:
    .ascii "L2_LINKER_ONLY_BAD_UID\n"
msg_bad_end:
