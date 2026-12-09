/*
 * main.c
 * Created on Nov 22, 2026
 * Author: @POEG1726
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "protocol.h"
#include "stc-power.h"

#define HOLD_OFFSET 203  /* T113 PG11/D4: bank G starts at 192. */
#define PIO_LABEL "2000000.pinctrl"
#define IMAGE_SIZE (STC_IMAGE_END + 6)
#define HB_PERIOD_MS 1000
#define HB_TIMEOUT_S 10
#define LOCK_WAIT_MS 2000
/* Driving the rails again, with no shutdown, ISP or flash fault pending. */
#define TAKEOVER_MASK (STATUS_TAKEOVER | STATUS_OFF_PENDING | STATUS_ISP_PENDING | \
                       STATUS_FLASH_ERROR)

static volatile sig_atomic_t stopping;

static void rescue(void);

/** @brief Open the board UART and exclude other tty users. */
static int claim_uart(int fd)
{
    if (ioctl(fd, TIOCEXCL) < 0)
        return -1;
    return stc_serial_mode(fd, B9600, 0);
}

/** @brief Take the shared STC lock, retrying for up to wait_ms. */
static int lock_stc(int wait_ms)
{
    struct timespec pause = { 0, 20 * 1000000L };
    int lock = open(STC_LOCK, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    int saved;
    if (lock < 0)
        return -1;
    for (;;) {
        if (flock(lock, LOCK_EX | LOCK_NB) == 0)
            return lock;
        if (errno != EWOULDBLOCK || wait_ms <= 0)
            break;
        nanosleep(&pause, NULL);
        wait_ms -= 20;
    }
    saved = errno;
    close(lock);
    errno = saved;
    return -1;
}

/** @brief Open and claim the UART after the lock is held. */
static int open_stc(void)
{
    int saved, fd = open(STC_TTY, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    if (claim_uart(fd) < 0) {
        saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

/** @brief Drop exclusivity before closing so the next tool can open the UART. */
static void close_stc(int fd)
{
    ioctl(fd, TIOCNXCL);
    close(fd);
}

/** @brief One locked request. The UART stays closed between requests so other
 *  tools only wait for the lock. */
static int exchange(uint8_t cmd, uint16_t value, uint16_t *reply, int wait_ms)
{
    int lock, fd, result, saved;
    lock = lock_stc(wait_ms);
    if (lock < 0)
        return -1;
    fd = open_stc();
    result = fd < 0 ? -1 : stc_request(fd, cmd, value, reply);
    saved = errno;
    if (fd >= 0)
        close_stc(fd);
    close(lock);
    errno = saved;
    return result;
}

static const char *cause_name(unsigned int cause)
{
    static const char *const names[] = {
        "none", "button", "stc-power-on", "stc-watchdog", "stc-reset", "heartbeat-timeout"
    };
    return cause < sizeof(names) / sizeof(names[0]) ? names[cause] : "unknown";
}

static void request_stop(int signum)
{
    (void)signum;
    stopping = 1;
}

/** @brief Beat every second until SIGTERM, then disarm the STC. */
static int heartbeat(void)
{
    struct sigaction action = { .sa_handler = request_stop };
    struct timespec next, now;
    unsigned long failures = 0;
    int last = -1, high;
    uint16_t reply;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    signal(SIGPIPE, SIG_IGN);
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!stopping) {
        if (exchange(CMD_HEARTBEAT, HB_TIMEOUT_S, &reply, 0) == 0) {
            high = reply >> 8;
            if (failures)
                fprintf(stderr, "STC8 heartbeat answered again after %lu failures.\n",
                        failures);
            if (high != last)
                fprintf(stderr, "STC8 heartbeat %s, %u s timeout, rails on because: %s\n",
                        high & HB_ARMED ? "armed" : "not armed", HB_TIMEOUT_S,
                        cause_name(high & HB_CAUSE_MASK));
            last = high;
            failures = 0;
        } else if (errno != EWOULDBLOCK) {
            /* Another tool holding the lock only skips a beat. */
            if (++failures == 1 || failures % 60 == 0)
                fprintf(stderr, "STC8 heartbeat failed %lu times: %s\n", failures,
                        strerror(errno));
            /* A rejected beat (firmware before 1.4) is not a silent STC. */
            if (errno == ETIMEDOUT) {
                rescue();
                last = -1;
            }
        }
        next.tv_sec += HB_PERIOD_MS / 1000;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec > next.tv_sec + 1)
            next = now; /* Do not burst after a long stall. */
        while (!stopping &&
               clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR)
            ;
    }
    if (exchange(CMD_HEARTBEAT, 0, &reply, LOCK_WAIT_MS) < 0) {
        perror("STC8 heartbeat disarm");
        return 1;
    }
    fprintf(stderr, "STC8 heartbeat disarmed.\n");
    return 0;
}

#ifdef STC_TEST_HOLD
/* Host tests have no PG11; log the transitions instead. */
static int hold_high(void)
{
    fprintf(stderr, "TEST UPDATE_HOLD high\n");
    return open("/dev/null", O_RDONLY | O_CLOEXEC);
}

static int hold_release(int line)
{
    fprintf(stderr, "TEST UPDATE_HOLD low\n");
    close(line);
    return 0;
}
#else
/** @brief Drive UPDATE_HOLD low again and drop the line handle. */
static int hold_release(int line)
{
    struct gpiohandle_data low = { 0 };
    int result = ioctl(line, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &low);
    close(line);
    return result;
}

/** @brief Request UPDATE_HOLD high atomically and return its line handle. */
static int hold_high(void)
{
    struct gpiochip_info info;
    struct gpiohandle_request req = {
        .lineoffsets = { HOLD_OFFSET },
        .flags = GPIOHANDLE_REQUEST_OUTPUT,
        .default_values = { 1 },
        .consumer_label = "kvmpanel-update-hold",
        .lines = 1
    };
    char path[32];
    unsigned int chip;
    int fd, result, saved;
    for (chip = 0; chip < 32; ++chip) {
        snprintf(path, sizeof(path), "/dev/gpiochip%u", chip);
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &info) < 0 ||
            strcmp(info.label, PIO_LABEL)) {
            close(fd);
            continue;
        }
        result = ioctl(fd, GPIO_GET_LINEHANDLE_IOCTL, &req);
        saved = errno;
        close(fd);
        errno = saved;
        return result == 0 ? req.fd : -1;
    }
    errno = ENODEV;
    return -1;
}
#endif

/** @brief Poll until the STC has restarted and drives the rails again.
 *  gone: a silent STC or a status without takeover was already seen. */
static int wait_takeover(int fd, int gone)
{
    struct timespec pause = { 0, 200 * 1000000L };
    unsigned int polls = 0;
    uint16_t status;
    while (!stopping) {
        nanosleep(&pause, NULL);
        if (stc_request(fd, CMD_STATUS, 0, &status) < 0 ||
            (status & TAKEOVER_MASK) != STATUS_TAKEOVER)
            gone = 1;
        else if (gone)
            return 0;
        if (++polls % 50 == 0)
            fprintf(stderr, "STC8 has not taken over again; UPDATE_HOLD stays high.\n");
    }
    errno = EINTR;
    return -1;
}

/** @brief Restart the STC while UPDATE_HOLD keeps the T113 powered. */
static int restart_held(int fd)
{
    uint16_t reply;
    int line = hold_high(), saved;
    if (line < 0)
        return -1;
    if (stc_request(fd, CMD_RESTART, RESTART_HELD, &reply) < 0) {
        saved = errno;
        hold_release(line);
        errno = saved;
        return -1;
    }
    if (wait_takeover(fd, 0) < 0)
        return -1; /* Interrupted: exiting drops the line handle. */
    return hold_release(line);
}

/** @brief The STC stopped answering. Hold the T113 rails before its own
 *  watchdog (about 6.8 s) resets it and floats the outputs, then hand back. */
static void rescue(void)
{
    uint16_t reply;
    int lock, fd, line;
    lock = lock_stc(LOCK_WAIT_MS);
    if (lock < 0)
        return;
    fd = open_stc();
    if (fd < 0)
        goto unlock;
    /* One lost frame is not a dead STC. */
    if (stc_request(fd, CMD_STATUS, 0, &reply) == 0 || errno != ETIMEDOUT)
        goto close;
    line = hold_high();
    if (line < 0) {
        perror("STC8 silent, UPDATE_HOLD unavailable");
        goto close;
    }
    fprintf(stderr, "STC8 silent; UPDATE_HOLD high until it restarts.\n");
    if (wait_takeover(fd, 1) == 0) {
        if (hold_release(line) < 0)
            perror("UPDATE_HOLD release");
        else
            fprintf(stderr, "STC8 drives the rails again; UPDATE_HOLD released.\n");
    }
close:
    close_stc(fd);
unlock:
    close(lock);
}

/** @brief Check for a writable durable mount after the init shutdown actions. */
static int mounts_quiet(int fd)
{
    static const char *const volatile_fs[] = {
        "rootfs", "ramfs", "tmpfs", "devtmpfs", "proc", "sysfs", "devpts",
        "cgroup", "cgroup2", "debugfs", "tracefs", "securityfs", "configfs",
        "mqueue", "pstore", "bpf", "hugetlbfs", "fusectl", "binfmt_misc"
    };
    FILE *file = fdopen(fd, "r");
    char *line = NULL, *options, *super, *type;
    size_t capacity = 0, i;
    int quiet = 0, saw_root = 0;
    if (!file)
        return 0;
    while (getline(&line, &capacity, file) >= 0) {
        char *separator = strstr(line, " - ");
        char *fields = line;
        char *mountpoint;
        if (!separator)
            goto done;
        *separator = '\0';
        for (i = 0; i < 4; ++i) {
            if (!strsep(&fields, " "))
                goto done;
        }
        mountpoint = strsep(&fields, " ");
        options = strsep(&fields, " ");
        fields = separator + 3;
        type = strsep(&fields, " ");
        if (!mountpoint || !options || !type || !strsep(&fields, " ") || !fields)
            goto done;
        super = fields;
        saw_root |= !strcmp(mountpoint, "/");
        if ((strncmp(options, "rw,", 3) && strcmp(options, "rw")) ||
            !strncmp(super, "ro", 2))
            continue;
        for (i = 0; i < sizeof(volatile_fs) / sizeof(volatile_fs[0]); ++i) {
            if (!strcmp(type, volatile_fs[i]))
                break;
        }
        if (i == sizeof(volatile_fs) / sizeof(volatile_fs[0])) {
            fprintf(stderr, "STC poweroff blocked by writable mount %s (%s).\n",
                    mountpoint, type);
            goto done;
        }
    }
    quiet = feof(file) && !ferror(file) && saw_root;
done:
    free(line);
    fclose(file);
    return quiet;
}

/** @brief Check that the swapoff action left no active swap. */
static int swaps_quiet(int fd)
{
    FILE *file = fdopen(fd, "r");
    char header[256];
    int quiet;
    if (!file)
        return 0;
    quiet = fgets(header, sizeof(header), file) && !strncmp(header, "Filename", 8) &&
        fgetc(file) == EOF && feof(file) && !ferror(file);
    fclose(file);
    return quiet;
}

/** @brief Run the init-only preparation or post-cleanup arm step. */
static int init_command(int argc, char **argv)
{
    int fd = atoi(argv[2]);
    uint16_t reply;
    uint8_t cmd = CMD_PREPARE_OFF;
    if (claim_uart(fd) < 0)
        return -1;
    if (argc == 5) {
        if (!mounts_quiet(atoi(argv[3])) || !swaps_quiet(atoi(argv[4]))) {
            stc_request(fd, CMD_CANCEL_OFF, 0, &reply);
            errno = EBUSY;
            return -1;
        }
        cmd = CMD_ARM_OFF;
    }
    return stc_request(fd, cmd, 0, &reply);
}

/** @brief Arm the STC after the systemd shutdown hook checks local storage. */
static int late_poweroff(int fd)
{
    int mounts, swaps, clean_mounts, clean_swaps, saved;
    uint16_t reply;

    mounts = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
    if (mounts < 0)
        return -1;
    swaps = open("/proc/swaps", O_RDONLY | O_CLOEXEC);
    if (swaps < 0) {
        saved = errno;
        close(mounts);
        errno = saved;
        return -1;
    }
    clean_mounts = mounts_quiet(mounts);
    clean_swaps = swaps_quiet(swaps);
    if (!clean_mounts || !clean_swaps) {
        stc_request(fd, CMD_CANCEL_OFF, 0, &reply);
        errno = EBUSY;
        return -1;
    }
    if (stc_request(fd, CMD_PREPARE_OFF, 0, &reply) < 0)
        return -1;
    if (stc_request(fd, CMD_ARM_OFF, 0, &reply) == 0)
        return 0;

    saved = errno;
    stc_request(fd, CMD_CANCEL_OFF, 0, &reply);
    errno = saved;
    return -1;
}

/** @brief Validate the local firmware image and hold PG11 across every ISP attempt. */
static int update(int fd, const char *path)
{
    uint8_t image[IMAGE_SIZE];
    uint16_t version, status;
    int line, retry = 0, signum;
    sigset_t signals;
    FILE *file = fopen(path, "rb");
    if (!file)
        return -1;
    if (fread(image, 1, sizeof(image), file) != sizeof(image) ||
        fgetc(file) != EOF || ferror(file) ||
        image[0] != 0x02 || memcmp(image + STC_IMAGE_END, "KVS8", 4)) {
        fclose(file);
        errno = EINVAL;
        return -1;
    }
    fclose(file);
    version = image[STC_IMAGE_END + 4] | ((uint16_t)image[STC_IMAGE_END + 5] << 8);
    if (stc_request(fd, CMD_STATUS, 0, &status) < 0)
        return -1;
    if (status != (STATUS_TAKEOVER | STATUS_ISP_ALLOWED)) {
        errno = EBUSY;
        return -1;
    }
    /* Firmware before 1.4 rejects this; the updater holds the lock, so the
     * heartbeat service cannot beat during the update. */
    stc_request(fd, CMD_HEARTBEAT, 0, &status);
    fprintf(stderr, "10-second forced shutdown is suspended during ISP. "
            "Keep T113 running while UPDATE_HOLD is asserted.\n");
    sigemptyset(&signals);
    sigaddset(&signals, SIGUSR1);
    if (sigprocmask(SIG_BLOCK, &signals, NULL) < 0)
        return -1;
    signal(SIGHUP, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    line = hold_high();
    if (line < 0)
        return -1;
    for (;;) {
        if (stc_update_attempt(fd, line, image, sizeof(image), version, retry) == 0) {
            close(line);
            printf("STC8 %04x restored its outputs. UPDATE_HOLD released.\n", version);
            return 0;
        }
        fprintf(stderr, "STC8 update incomplete (%s). UPDATE_HOLD stays high. "
                "Send SIGUSR1 to PID %ld to retry this image.\n",
                strerror(errno), (long)getpid());
        do {
            signum = 0;
        } while (sigwait(&signals, &signum) || signum != SIGUSR1);
        retry = 1;
    }
}

/** @brief Run an exclusive board power command. */
int main(int argc, char **argv)
{
    int fd, lock, result;
    uint16_t status, version;
    if ((argc == 3 && !strcmp(argv[1], "init-prepare")) ||
        (argc == 5 && !strcmp(argv[1], "init-arm"))) {
        /* Only BusyBox PID 1 can request these steps with its inherited FDs. */
        if (getppid() != 1)
            return 2;
        if (init_command(argc, argv) == 0)
            return 0;
        perror(argv[1]);
        return 1;
    }
    if (argc == 2 && !strcmp(argv[1], "heartbeat"))
        return heartbeat();
    if (!((argc == 2 && (!strcmp(argv[1], "status") || !strcmp(argv[1], "late-poweroff") ||
                         !strcmp(argv[1], "restart"))) ||
          (argc == 3 && !strcmp(argv[1], "restart") && !strcmp(argv[2], "--power-cycle")) ||
          (argc == 4 && !strcmp(argv[1], "update") && !strcmp(argv[2], "--hold-wired")))) {
        fprintf(stderr, "Usage: %s status | heartbeat | restart [--power-cycle] | late-poweroff | "
                "update --hold-wired IMAGE.bin\n", argv[0]);
        return 2;
    }
    lock = lock_stc(LOCK_WAIT_MS);
    if (lock < 0) {
        perror("STC power lock");
        return 1;
    }
    fd = open_stc();
    if (fd < 0) {
        perror(STC_TTY);
        return 1;
    }
    if (argc == 4) {
        result = update(fd, argv[3]);
    } else if (!strcmp(argv[1], "late-poweroff")) {
        result = late_poweroff(fd);
    } else if (!strcmp(argv[1], "restart") && argc == 3) {
        /* The STC cuts the rails at once; flush what we can first. */
        sync();
        result = stc_request(fd, CMD_RESTART, RESTART_POWER_CYCLE, &status);
        if (!result)
            printf("STC8 is cutting power and restarting; the board powers on in about 1 s.\n");
    } else if (!strcmp(argv[1], "restart")) {
        struct sigaction action = { .sa_handler = request_stop };
        sigemptyset(&action.sa_mask);
        sigaction(SIGINT, &action, NULL);
        sigaction(SIGTERM, &action, NULL);
        result = restart_held(fd);
        if (!result)
            printf("STC8 restarted; UPDATE_HOLD kept the T113 powered.\n");
    } else {
        result = stc_request(fd, CMD_VERSION, 0, &version) ||
            stc_request(fd, CMD_STATUS, 0, &status);
        if (!result)
            printf("STC8 %04x main=%d pd=%d reset_released=%d power_flag=%d "
                   "shutdown_pending=%d isp_pending=%d flash_error=%d isp_allowed=%d\n",
                   version, !!(status & STATUS_MAIN), !!(status & STATUS_PD),
                   !!(status & STATUS_RESET_RELEASED), !!(status & STATUS_FLAG),
                   !!(status & STATUS_OFF_PENDING), !!(status & STATUS_ISP_PENDING),
                   !!(status & STATUS_FLASH_ERROR), !!(status & STATUS_ISP_ALLOWED));
    }
    if (result)
        perror("STC power");
    close_stc(fd);
    close(lock);
    return result ? 1 : 0;
}
