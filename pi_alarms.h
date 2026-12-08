#include <syslog.h>

#define MAX_ALARMS 140

#define NORMAL   0
#define WARNING  1
#define CRITICAL 2

#define TEMP_WARN 70
#define TEMP_CRIT 80
#define CPU_WARN  85
#define CPU_CRIT  95
#define RAM_WARN  85
#define RAM_CRIT  95
#define DISK_WARN 80
#define DISK_CRIT 90
#define NET_WARN  80
#define NET_CRIT  95

typedef struct {
    int level;
    int pending;
    time_t since;
    char label[128];
    char text[32];
} Alarm;

static Alarm alarms[MAX_ALARMS];
static int alarm_count = 6;
static int alarm_cursor = 0;

static int stat_cpu = -1;
static int stat_ram = -1;
static int stat_disk = -1;
static double stat_temp = -999;
static char stat_net[128] = "NET N/A";

static char expected[MAX_JAILS][128];
static int expected_count = 0;
static int running_jails = 0;

static time_t monotonic_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

static const char *level_name(int level)
{
    if (level == CRITICAL)
        return "CRITICAL";
    if (level == WARNING)
        return "WARNING";
    return "NORMAL";
}

static void set_alarm(int id, int level,
    const char *text, int delay)
{
    Alarm *a = &alarms[id];
    time_t now = monotonic_seconds();

    snprintf(a->text, sizeof(a->text),
        "%s", text);

    if (a->level == level) {
        a->pending = level;
        a->since = now;
        return;
    }

    if (a->pending != level) {
        a->pending = level;
        a->since = now;
    }

    /* Delay activation/escalation, not recovery. */
    if (level > a->level &&
        now - a->since < delay)
        return;

    syslog(level == CRITICAL ? LOG_CRIT :
        level == WARNING ? LOG_WARNING : LOG_NOTICE,
        "%s: %s -> %s (%s)",
        a->label, level_name(a->level),
        level_name(level), text);

    a->level = level;
}

static void metric_alarm(int id, double value,
    double warn, double crit, double hysteresis,
    int delay, const char *label, const char *unit)
{
    if (value < 0) {
        alarms[id].pending = alarms[id].level;
        return;
    }

    int current = alarms[id].level;
    int next = NORMAL;

    if (value >= crit ||
        (current == CRITICAL &&
         value >= crit - hysteresis))
        next = CRITICAL;

    else if (value >= warn ||
        (current >= WARNING &&
         value >= warn - hysteresis))
        next = WARNING;

    char message[32];

    snprintf(message, sizeof(message),
        "! %s %.0f%s !", label, value, unit);

    set_alarm(id, next, message, delay);
}

static void init_alarms(void)
{
    const char *labels[] = {
        "CPU temperature",
        "CPU utilization",
        "Memory utilization",
        "Disk utilization",
        "Network utilization",
        "Ethernet link"
    };

    for (int i = 0; i < 6; i++)
        snprintf(alarms[i].label,
            sizeof(alarms[i].label), "%s", labels[i]);

    const char *env = getenv("PI_DISPLAY_EXPECTED_JAILS");

    if (!env || !*env)
        return;

    char *copy = strdup(env);
    if (!copy)
        return;

    char *save = NULL;
    char *name = strtok_r(copy, " \t", &save);

    while (name && expected_count < MAX_JAILS) {
        snprintf(expected[expected_count],
            sizeof(expected[expected_count]),
            "%s", name);

        snprintf(alarms[alarm_count].label,
            sizeof(alarms[alarm_count].label),
            "Jail %.120s", name);

        expected_count++;
        alarm_count++;

        name = strtok_r(NULL, " \t", &save);
    }

    free(copy);
}

static void sample_stats(void)
{
    stat_cpu = cpu_usage();
    stat_temp = temperature();
    stat_ram = ram_usage();
    stat_disk = disk_usage();

    network_text(stat_net, sizeof(stat_net));

    metric_alarm(0, stat_temp,
        TEMP_WARN, TEMP_CRIT, 3, 0, "TEMP", "C");

    metric_alarm(1, stat_cpu,
        CPU_WARN, CPU_CRIT, 5, 60, "CPU", "%");

    metric_alarm(2, stat_ram,
        RAM_WARN, RAM_CRIT, 5, 0, "RAM", "%");

    metric_alarm(3, stat_disk,
        DISK_WARN, DISK_CRIT, 3, 0, "DISK", "%");

    double rx, tx;

    if (sscanf(stat_net, "RX%lf%% TX%lf%%",
        &rx, &tx) == 2) {

        metric_alarm(4, rx > tx ? rx : tx,
            NET_WARN, NET_CRIT, 5, 30, "NET", "%");
    } else {
        alarms[4].pending = alarms[4].level;
    }

    if (strcmp(stat_net, "NET LINK DOWN") == 0) {
        set_alarm(5, CRITICAL, "! LINK DOWN !", 0);
    } else if (sscanf(stat_net, "RX%lf%% TX%lf%%",
        &rx, &tx) == 2) {
        set_alarm(5, NORMAL, "LINK UP", 0);
    }

    running_jails = get_jails();

    if (running_jails < 0)
        return;

    for (int i = 0; i < expected_count; i++) {
        int found = 0;

        for (int j = 0; j < running_jails; j++) {
            if (strcmp(expected[i], jails[j]) == 0) {
                found = 1;
                break;
            }
        }

        char message[32];

        snprintf(message, sizeof(message),
            "! %.7s DOWN !", expected[i]);

        /* Allow jail startup a little time. */
        set_alarm(6 + i,
            found ? NORMAL : CRITICAL,
            message, 15);
    }
}

static void show_alarm(void)
{
    if (!running)
        return;

    for (int i = 0; i < alarm_count; i++) {
        int id = (alarm_cursor + i) % alarm_count;
        Alarm *a = &alarms[id];

        if (a->level == NORMAL)
            continue;

        alarm_cursor = (id + 1) % alarm_count;

        if (a->level == CRITICAL) {
            invert_text = 0;
            oled_text(2, a->text);
            oled_write(0x00, 0xA7);
        } else {
            oled_write(0x00, 0xA6);
            invert_text = 1;
            oled_text(2, a->text);
        }

        sleep(PAGE_SECONDS);

        oled_write(0x00, 0xA6);
        invert_text = 0;

        return;
    }
}

static void show_page(const char *line)
{
    if (!running)
        return;

    invert_text = 0;
    oled_text(2, line);
    sleep(PAGE_SECONDS);

    if (!running)
        return;

    sample_stats();
    show_alarm();
}
