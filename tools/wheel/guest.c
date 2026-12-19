// Minimal diskless guest. Report only relative wheel and synthetic pointer events.
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

int main(void)
{
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    int serial = open("/dev/ttyS0", O_WRONLY);
    dup2(serial, 1);
    setbuf(stdout, NULL);
    int module = open("/virtio_input.ko", O_RDONLY);
    if (syscall(SYS_finit_module, module, "", 0))
        printf("Module error %m\n");
    sleep(2);
    struct pollfd fds[32];
    int count = 0;
    for (int i = 0; i < 32; ++i) {
        char path[64], name[128] = {0};
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        int clock = CLOCK_MONOTONIC;
        ioctl(fd, EVIOCSCLOCKID, &clock);
        printf("DEVICE %d %s\n", count, name);
        fds[count++] = (struct pollfd){fd, POLLIN, 0};
    }
    puts("READY");
    for (;;) {
        if (poll(fds, count, -1) < 0)
            continue;
        for (int i = 0; i < count; ++i) {
            if (!(fds[i].revents & POLLIN))
                continue;
            struct input_event samples[64];
            int bytes = read(fds[i].fd, samples, sizeof(samples));
            for (int n = 0; n < bytes / (int)sizeof(samples[0]); ++n) {
                struct input_event *e = &samples[n];
                if (e->type == EV_REL || e->type == EV_ABS ||
                    (e->type == EV_KEY && e->code == BTN_LEFT))
                    printf("EVENT %ld %d %d %d %d\n",
                           e->time.tv_sec * 1000000L + e->time.tv_usec, i,
                           e->type, e->code, e->value);
            }
        }
    }
}
