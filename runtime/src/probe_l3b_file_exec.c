/* L3b probe: static binary (NO linker64, NO .so) isolating ONE executable file mapping
 * from the app's own data directory (/data/local/tmp/l3b_code.bin, SELinux app_data_file),
 * with kernel-synced breadcrumbs BEFORE open, BEFORE mmap(PROT_READ|PROT_EXEC), and BEFORE call.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

#define PR_SMT_TRACE 0x534D5401L

static void sync_crumb(const char* msg) {
    (void)prctl(PR_SMT_TRACE, (unsigned long)msg, 0, 0, 0);
}

int main(void) {
    const char* path = "/data/local/tmp/l3b_code.bin";
    sync_crumb("l3b: entered main; about to open /data/local/tmp/l3b_code.bin");
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        int e = errno;
        sync_crumb("l3b: open FAILED");
        printf("L3B_FAIL_OPEN errno=%d\n", e);
        fflush(stdout);
        return 20;
    }

    sync_crumb("l3b: open OK; about to mmap 4096 PROT_READ|PROT_EXEC MAP_PRIVATE fd");
    void* p = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) {
        int e = errno;
        close(fd);
        sync_crumb("l3b: mmap(PROT_READ|PROT_EXEC) FAILED");
        printf("L3B_FAIL_MMAP errno=%d\n", e);
        fflush(stdout);
        return 21;
    }

    sync_crumb("l3b: mmap OK; about to call mapped executable page");
    int (*fn)(void) = (int (*)(void))p;
    int res = fn();

    sync_crumb("l3b: mapped call returned; about to munmap+close");
    munmap(p, 4096);
    close(fd);

    if (res != 42) {
        sync_crumb("l3b: BAD_RETURN_VALUE");
        printf("L3B_BAD_RET res=%d\n", res);
        fflush(stdout);
        return 22;
    }

    sync_crumb("l3b: L3B_FILE_EXEC_OK res=42");
    printf("L3B_FILE_EXEC_OK pid=%d uid=%u res=%d addr=%p\n",
           getpid(), (unsigned)getuid(), res, p);
    fflush(stdout);
    return 0;
}
