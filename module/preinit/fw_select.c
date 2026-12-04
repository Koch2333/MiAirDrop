/*
 * KernelSU preinit: point firmware_class at the module's firmware directory.
 *
 * A "pending" marker is written before selecting and removed by controller.sh
 * once the live firmware version is confirmed. If it is still present at the
 * next boot, that boot crashed or hung: rename it to "skipped" and stay on the
 * stock firmware. controller.sh then disables the module.
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef STATE
#define STATE "/metadata/miairdrop"
#endif
#define PENDING STATE "/pending"
#define SKIPPED STATE "/skipped"
#ifndef PARAM
#define PARAM "/sys/module/firmware_class/parameters/path"
#endif

static int write_file(const char *path, const char *data, int sync)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    size_t len = strlen(data);
    int rc = write(fd, data, len) == (ssize_t)len && (!sync || !fsync(fd)) ? 0 : -1;
    close(fd);
    return rc;
}

static void sync_dir(const char *path)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s FIRMWARE_DIR\n", argv[0]);
        return 2;
    }
    mkdir(STATE, 0700);
    if (!access(PENDING, F_OK)) {
        rename(PENDING, SKIPPED);
        sync_dir(STATE);
        puts("miairdrop: previous boot unconfirmed, using stock firmware");
        return 0;
    }
    /* The marker must be durable before the firmware can be requested. */
    if (write_file(PENDING, "1\n", 1)) {
        perror("miairdrop: pending");
        return 1;
    }
    sync_dir(STATE);
    if (write_file(PARAM, argv[1], 0)) {
        perror("miairdrop: firmware_class.path");
        unlink(PENDING);
        return 1;
    }
    printf("miairdrop: firmware path %s\n", argv[1]);
    return 0;
}
