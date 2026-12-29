#include <stdio.h>
#include <unistd.h>

int main(void) {
    printf("%s pid=%d uid=%u\n", PROBE_TAG, getpid(), (unsigned)getuid());
    fflush(stdout);
    return 0;
}
