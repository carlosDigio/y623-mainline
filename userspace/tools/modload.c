// SPDX-License-Identifier: GPL-2.0
/* modload FILE [name=value ...] -- load a kernel module with parameters.
 * Our busybox insmod is built without CONFIG_FEATURE_CMDLINE_MODULE_OPTIONS
 * and silently drops them. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    char params[512] = "";
    size_t len = 0;
    int fd, i;

    if (argc < 2) {
        fprintf(stderr, "usage: modload FILE [name=value ...]\n");
        return 2;
    }
    for (i = 2; i < argc; i++) {
        int n = snprintf(params + len, sizeof(params) - len, "%s%s", len ? " " : "", argv[i]);
        if (n < 0 || (size_t)n >= sizeof(params) - len) {
            fprintf(stderr, "modload: parameters too long\n");
            return 2;
        }
        len += n;
    }
    fd = open(argv[1], O_RDONLY | O_CLOEXEC);
    if (fd < 0 || syscall(SYS_finit_module, fd, params, 0) != 0) {
        fprintf(stderr, "modload: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    return 0;
}
