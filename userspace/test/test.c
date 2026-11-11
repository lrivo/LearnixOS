#include <unistd.h>

static char *newargv[] = { "echo", "test", "argv", "zio", "123443434343" };

int main(void) {
    execve("/boot/echo", newargv, NULL);
    return 0;
}
