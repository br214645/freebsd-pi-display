#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <sys/resource.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <dev/iicbus/iic.h>
#include "oled_fonts.h"

#define PAGE_SECONDS 3
#define MAX_JAILS 128

static int fd;
static volatile sig_atomic_t running = 1;

static void stop_handler(int sig)
{
    (void)sig;
    running = 0;
}

/* Working FreeBSD I2C transport */
static void oled_write(uint8_t control, uint8_t value)
{
    uint8_t msg[2] = {control, value};

    struct iic_msg transfer = {
        .slave = 0x3C << 1,
        .flags = IIC_M_WR,
        .len = sizeof(msg),
        .buf = msg
    };

    struct iic_rdwr_data transaction = {
        .msgs = &transfer,
        .nmsgs = 1
    };

    if (ioctl(fd, I2CRDWR, &transaction) < 0) {
        perror("I2CRDWR");
        exit(1);
    }

    usleep(500);
}

static void oled_init(void)
{
    uint8_t init[] = {
        0xAE, 0x40, 0xB0, 0xC8,
        0x81, 0x7F, 0xA1, 0xA6,
        0xA8, 0x1F, 0xD3, 0x00,
        0xD5, 0xF0, 0xD9, 0x22,
        0xDA, 0x02, 0xDB, 0x49,
        0x8D, 0x14, 0x20, 0x02,
        0xA4, 0xAF
    };

    fd = open("/dev/iic0", O_RDWR);

    if (fd < 0) {
        perror("open");
        exit(1);
    }

    for (size_t i = 0; i < sizeof(init); i++)
        oled_write(0x00, init[i]);

    usleep(150000);
}

/* Uppercase, centred, 8x16 font */
static int invert_text = 0;

static void oled_text(int page, const char *str)
{
    char line[17];
    size_t len = strlen(str);

    if (len > 16)
        len = 16;

    memset(line, ' ', 16);
    line[16] = '\0';

    int start = (16 - len) / 2;

    for (size_t i = 0; i < len; i++)
        line[start + i] =
            toupper((unsigned char)str[i]);

    for (int half = 0; half < 2; half++) {
        oled_write(0x00, 0xB0 + page + half);
        oled_write(0x00, 0x00);
        oled_write(0x00, 0x10);

        for (int pos = 0; pos < 16; pos++) {
            unsigned char c = line[pos];

            if (c < 32 || c > 126)
                c = '?';

            for (int i = 0; i < 8; i++)
                oled_write(0x40,
                    F8X16[(c - 32) * 16 + half * 8 + i] ^ (invert_text ? 0xFF : 0x00));
        }
    }
}

/* CPU utilization */
static int cpu_usage(void)
{
    static long previous[CPUSTATES];
    static int initialized = 0;

    long current[CPUSTATES];
    size_t len = sizeof(current);
    long total = 0;
    long idle = 0;

    if (sysctlbyname("kern.cp_time",
        current, &len, NULL, 0) != 0)
        return -1;

    if (!initialized) {
        memcpy(previous, current, sizeof(current));
        initialized = 1;
        return -1;
    }

    for (int i = 0; i < CPUSTATES; i++)
        total += current[i] - previous[i];

    idle = current[CP_IDLE] - previous[CP_IDLE];

    memcpy(previous, current, sizeof(current));

    return total > 0 ?
        (int)(100.0 * (total - idle) / total + 0.5) : -1;
}

/* CPU temperature */
static double temperature(void)
{
    int temp;
    size_t len = sizeof(temp);

    if (sysctlbyname("dev.cpu.0.temperature",
        &temp, &len, NULL, 0) != 0)
        return -999.0;

    return (temp - 2732) / 10.0;
}

/* Memory utilization, excluding reclaimable inactive pages */
static uint64_t sysnum(const char *name)
{
    uint64_t value = 0;
    size_t len = sizeof(value);

    if (sysctlbyname(name, &value, &len, NULL, 0) != 0)
        return 0;

    return value;
}

static int ram_usage(void)
{
    uint64_t total = sysnum("vm.stats.vm.v_page_count");
    uint64_t freep = sysnum("vm.stats.vm.v_free_count");
    uint64_t inactive = sysnum("vm.stats.vm.v_inactive_count");

    if (!total || freep + inactive > total)
        return -1;

    return 100 * (total - freep - inactive) / total;
}

/* Root filesystem utilization */
static int disk_usage(void)
{
    struct statfs fs;

    if (statfs("/", &fs) != 0 || !fs.f_blocks)
        return -1;

    double used = fs.f_blocks - fs.f_bfree;
    double available = fs.f_bavail;

    return used + available > 0 ?
        (int)(100.0 * used / (used + available) + 0.5) : -1;
}

/* Uptime */
static void uptime_text(char *out, size_t size)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);

    long seconds = ts.tv_sec;
    long days = seconds / 86400;
    long hours = (seconds / 3600) % 24;
    long mins = (seconds / 60) % 60;

    snprintf(out, size, "UP %ldD %02ldH %02ldM",
        days, hours, mins);
}

/* Physical Ethernet interface and address */
static char iface[IFNAMSIZ] = "genet0";
static char ipaddr[INET_ADDRSTRLEN] = "NO IP";

static void find_network(void)
{
    struct ifaddrs *list, *ifa;

    if (getifaddrs(&list) != 0)
        return;

    for (ifa = list; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr)
            continue;

        if (strcmp(ifa->ifa_name, iface) != 0)
            continue;

        if (ifa->ifa_addr->sa_family != AF_INET)
            continue;

        struct sockaddr_in *sa =
            (struct sockaddr_in *)ifa->ifa_addr;

        if (strcmp(ipaddr, "NO IP") == 0)
            inet_ntop(AF_INET, &sa->sin_addr,
                ipaddr, sizeof(ipaddr));

        if (ifa->ifa_netmask != NULL &&
            ((struct sockaddr_in *)ifa->ifa_netmask)->sin_addr.s_addr == 0xffffffff)
            continue;

        inet_ntop(AF_INET, &sa->sin_addr,
            ipaddr, sizeof(ipaddr));

        break;
    }

    freeifaddrs(list);
}

/* Network bandwidth utilization */
static void network_text(char *out, size_t size)
{
    static uint64_t prev_rx, prev_tx;
    static double prev_time;
    static int initialized;

    struct ifaddrs *list, *ifa;
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);

    double now = ts.tv_sec + ts.tv_nsec / 1e9;

    snprintf(out, size, "NET N/A");

    if (getifaddrs(&list) != 0)
        return;

    for (ifa = list; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || !ifa->ifa_data)
            continue;

        if (strcmp(ifa->ifa_name, iface) != 0 ||
            ifa->ifa_addr->sa_family != AF_LINK)
            continue;

        struct if_data *d = ifa->ifa_data;

        uint64_t rx = d->ifi_ibytes;
        uint64_t tx = d->ifi_obytes;
        double speed = d->ifi_baudrate;
        double elapsed = now - prev_time;

        if (d->ifi_link_state == LINK_STATE_DOWN) {
            snprintf(out, size, "NET LINK DOWN");
            initialized = 0;
            break;
        }

        if (initialized && speed > 0 && elapsed > 0 &&
            rx >= prev_rx && tx >= prev_tx) {
            double rp = (rx - prev_rx) * 800.0 /
                (elapsed * speed);
            double tp = (tx - prev_tx) * 800.0 /
                (elapsed * speed);

            snprintf(out, size, "RX%.1f%% TX%.1f%%",
                rp, tp);
        }

        prev_rx = rx;
        prev_tx = tx;
        prev_time = now;
        initialized = 1;
        break;
    }

    freeifaddrs(list);
}

/* Discover running jail names */
static char jails[MAX_JAILS][128];

static int get_jails(void)
{
    FILE *fp = popen("/usr/sbin/jls name", "r");
    int count = 0;

    if (!fp)
        return -1;

    while (count < MAX_JAILS &&
        fgets(jails[count], sizeof(jails[count]), fp)) {

        jails[count][strcspn(jails[count], "\r\n")] = 0;

        if (jails[count][0])
            count++;
    }

    if (pclose(fp) != 0)
        return -1;

    return count;
}


#include "pi_alarms.h"

int main(int argc, char **argv)
{
    char host[256];
    char line[128];

    if (argc > 1)
        snprintf(iface, sizeof(iface), "%s", argv[1]);

    signal(SIGTERM, stop_handler);
    signal(SIGINT, stop_handler);

    openlog("pi-display", LOG_PID, LOG_DAEMON);

    if (gethostname(host, sizeof(host)) != 0)
        strcpy(host, "FREEBSD");

    host[sizeof(host) - 1] = 0;

    char *dot = strchr(host, '.');

    if (dot)
        *dot = 0;

    init_alarms();
    oled_init();

    oled_text(0, host);
    sample_stats();

    syslog(LOG_NOTICE, "Display service started");

    while (running) {
        /* IP address */
        strcpy(ipaddr, "NO IP");
        find_network();
        show_page(ipaddr);

        /* CPU and temperature */
        if (stat_cpu >= 0 && stat_temp >= 0)
            snprintf(line, sizeof(line),
                "CPU %d%% %.1fC",
                stat_cpu, stat_temp);
        else
            snprintf(line, sizeof(line),
                "CPU/TEMP N/A");

        show_page(line);

        /* Disk and RAM */
        snprintf(line, sizeof(line),
            "DSK%d%% RAM%d%%", stat_disk, stat_ram);

        show_page(line);

        /* Uptime */
        uptime_text(line, sizeof(line));
        show_page(line);

        /* Jail summary */
        if (running_jails < 0) {
            snprintf(line, sizeof(line), "JAILS N/A");
        } else if (expected_count > 0) {
            int up = 0;

            for (int i = 0; i < expected_count; i++)
                for (int j = 0; j < running_jails; j++)
                    if (!strcmp(expected[i], jails[j])) {
                        up++;
                        break;
                    }

            snprintf(line, sizeof(line),
                "JAILS: %d/%d UP", up, expected_count);
        } else {
            snprintf(line, sizeof(line),
                "JAILS: %d", running_jails);
        }

        /* Snapshot names since sampling can refresh them. */
        char names[MAX_JAILS][128];
        int count = running_jails;

        memcpy(names, jails, sizeof(names));

        show_page(line);

        /* Running jail names */
        line[0] = 0;

        for (int i = 0; i < count && running; i++) {
            char name[17];

            snprintf(name, sizeof(name),
                "%.16s", names[i]);

            if (strlen(line) + strlen(name) +
                (line[0] ? 1 : 0) > 16) {
                show_page(line);
                line[0] = 0;
            }

            if (line[0])
                strcat(line, " ");

            strcat(line, name);
        }

        if (line[0])
            show_page(line);

        /* Network utilization */
        show_page(stat_net);
    }

    oled_write(0x00, 0xA6);
    oled_write(0x00, 0xAE);
    close(fd);

    syslog(LOG_NOTICE, "Display service stopped");
    closelog();

    return 0;
}
