#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/mman.h>

static char *newargv[] = { "/boot/echo", "test argv", "zio pera" };

int main(void) {
    execve("/boot/echo", newargv, NULL);
    return 0;
}
