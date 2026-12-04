#include "notify.h"
#include "settings.h"
#include <Preferences.h>
#include <stdarg.h>

#define QN 8
#define QLEN 160

static char    queue[QN][QLEN];
static uint8_t head = 0, count = 0;
static portMUX_TYPE qmux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t mask = ALERT_ALL;
static bool    loaded = false;

static void load() {
    if (loaded) return;
    loaded = true;
    Preferences p;
    p.begin("alerts", true);
    mask = p.getUChar("mask", ALERT_ALL) & ALERT_ALL;
    p.end();
}

uint8_t alerts_mask() { load(); return mask; }

bool alerts_set(uint8_t m) {
    load();
    mask = m & ALERT_ALL;
    Preferences p;
    p.begin("alerts", false);
    p.putUChar("mask", mask);
    p.end();
    return true;
}

void notify_post(uint8_t type, const char *fmt, ...) {
    load();
    if (!(mask & type) || !settings_telegramConfigured()) return;
    char buf[QLEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    portENTER_CRITICAL(&qmux);
    uint8_t slot = (head + count) % QN;
    if (count == QN) { head = (head + 1) % QN; slot = (head + count - 1) % QN; }    // full: the oldest message goes
    else count++;
    memcpy(queue[slot], buf, QLEN);
    portEXIT_CRITICAL(&qmux);
}

bool notify_take(char *out, size_t cap) {
    bool got = false;
    portENTER_CRITICAL(&qmux);
    if (count) { strlcpy(out, queue[head], cap); head = (head + 1) % QN; count--; got = true; }
    portEXIT_CRITICAL(&qmux);
    return got;
}
