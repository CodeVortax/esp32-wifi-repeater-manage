#include "telegram_bot.h"
#include "config.h"
#include "settings.h"
#include "quota_manager.h"
#include "diagnostics.h"
#include "wifi_repeater.h"
#include "backup.h"
#include "tgbackup.h"
#include "notify.h"
#include "history.h"
#include <esp_heap_caps.h>
#include <WiFiClientSecure.h>
#include <UniversalTelegramBot.h>
#include <new>

static String formatStatus() {
    // Heap, not stack: the device struct is large and this task's stack is small.
    DeviceUsage *devs = new (std::nothrow) DeviceUsage[MAX_TRACKED_DEVICES];
    if (!devs) return "Out of memory, try again.";
    int n = quota_snapshot(devs, MAX_TRACKED_DEVICES);
    if (n == 0) { delete[] devs; return "No devices seen yet."; }

    String out = "Devices:\n";
    for (int i = 0; i < n; i++) {
        char label[48];
        if (devs[i].name[0]) snprintf(label, sizeof(label), "%s", devs[i].name);
        else                 snprintf(label, sizeof(label), "User %u", devs[i].userNo);
        char line[160];
        snprintf(line, sizeof(line), "%s %s (%s)  %.0f/%s MB %s%s\n",
                 devs[i].online ? "●" : "○",
                 label,
                 devs[i].macStr,
                 devs[i].bytesToday / (1024.0 * 1024.0),
                 devs[i].dailyLimitMB ? String(devs[i].dailyLimitMB).c_str() : "unlimited",
                 devs[i].blocked ? "[BLOCKED] " : "",
                 devs[i].whitelisted ? "[WHITELIST]" : "");
        out += line;
    }
    delete[] devs;
    return out;
}

// Uploads the encrypted backup as a Telegram document (plain multipart POST over the task's TLS client).
static bool sendDocument(WiFiClientSecure &c, const String &token, const String &chatId, const String &fileName,
                         const char *data, size_t len, const String &caption, String &note) {
    c.stop();                                                      // the bot library may still hold its connection
    if (!c.connect("api.telegram.org", 443)) { note = "connect failed"; return false; }
    const String b = "----vortaxbak7MA4YWxkTrZu0gW";
    String head = "--" + b + "\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n" + chatId + "\r\n"
                  "--" + b + "\r\nContent-Disposition: form-data; name=\"caption\"\r\n\r\n" + caption + "\r\n"
                  "--" + b + "\r\nContent-Disposition: form-data; name=\"document\"; filename=\"" + fileName +
                  "\"\r\nContent-Type: application/octet-stream\r\n\r\n";
    String tail = "\r\n--" + b + "--\r\n";
    size_t total = head.length() + len + tail.length();
    c.print("POST /bot" + token + "/sendDocument HTTP/1.1\r\nHost: api.telegram.org\r\n"
            "Content-Type: multipart/form-data; boundary=" + b + "\r\nContent-Length: " + String((unsigned)total) +
            "\r\nConnection: close\r\n\r\n");
    c.print(head);
    for (size_t off = 0; off < len;) {
        size_t n = len - off < 1024 ? len - off : 1024;
        if (c.write((const uint8_t *)data + off, n) != n) { note = "upload interrupted"; c.stop(); return false; }
        off += n;
        vTaskDelay(1);
    }
    c.print(tail);
    uint32_t t0 = millis();
    while (millis() - t0 < 20000 && c.connected() && !c.available()) vTaskDelay(pdMS_TO_TICKS(20));
    String status = c.readStringUntil('\n');
    c.stop();
    bool ok = status.indexOf(" 200") > 0;
    note = ok ? String("sent") : status.substring(0, 40);
    return ok;
}

static bool runBackup(WiFiClientSecure &c, const String &token, const String &owner, String &note) {
    char pw[72];
    if (!tgbackup_getPassword(pw, sizeof(pw))) { note = "no backup password"; return false; }
    size_t len = 0;
    char *b64 = backup_sealNow(pw, len);
    memset(pw, 0, sizeof(pw));
    if (!b64) { note = "could not build the backup (low memory?)"; return false; }
    time_t now = time(nullptr);
    struct tm t; localtime_r(&now, &t);
    char name[40];
    snprintf(name, sizeof(name), "repeater-%04d%02d%02d.vortaxbak", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    bool ok = sendDocument(c, token, owner, name, b64, len, history_lastDigestText(), note);
    free(b64);
    return ok;
}

static void handleCommand(UniversalTelegramBot &bot, const String &chatId, String text) {
    text.trim();
    int sp = text.indexOf(' ');
    String cmd = (sp < 0) ? text : text.substring(0, sp);
    String arg = (sp < 0) ? ""   : text.substring(sp + 1);
    arg.trim();
    cmd.toLowerCase();
    int at = cmd.indexOf('@');                    // "/status@MyBot" in groups
    if (at > 0) cmd = cmd.substring(0, at);

    if (cmd == "/status") {
        bot.sendMessage(chatId, formatStatus(), "");
    } else if (cmd == "/block") {
        bot.sendMessage(chatId, quota_block(arg.c_str()) ? "Blocked " + arg : "Device not found", "");
    } else if (cmd == "/unblock") {
        bot.sendMessage(chatId, quota_unblock(arg.c_str()) ? "Unblocked " + arg : "Device not found", "");
    } else if (cmd == "/whitelist" || cmd == "/unwhitelist") {
        bool on = (cmd == "/whitelist");
        bot.sendMessage(chatId, quota_setWhitelist(arg.c_str(), on) ? (on ? "Whitelisted " : "Removed from whitelist ") + arg
                                                                      : "Device not found", "");
    } else if (cmd == "/setquota") {
        int sp2 = arg.indexOf(' ');
        if (sp2 < 0) { bot.sendMessage(chatId, "Usage: /setquota AA:BB:CC:DD:EE:FF 500  (MB, 0 = unlimited)", ""); return; }
        String mac = arg.substring(0, sp2);
        long mb = arg.substring(sp2 + 1).toInt();
        if (mb < 0 || mb > 10000000) { bot.sendMessage(chatId, "Quota must be 0 - 10000000 MB", ""); return; }
        bot.sendMessage(chatId, quota_setLimit(mac.c_str(), (uint32_t)mb) ? "Quota updated" : "Device not found", "");
    } else if (cmd == "/ping") {
        bot.sendMessage(chatId, diagnostics_pingBlocking(arg.length() ? arg : "8.8.8.8"), "");
    } else if (cmd == "/backup") {
        if (!tgbackup_passwordSet()) { bot.sendMessage(chatId, "Set a backup password in the dashboard first (System > Telegram backup).", ""); return; }
        tgbackup_requestNow();
        bot.sendMessage(chatId, "Backup queued - it arrives in a moment.", "");
    } else if (cmd == "/help" || cmd == "/start") {
        bot.sendMessage(chatId,
            "/status\n/block <mac>\n/unblock <mac>\n/whitelist <mac>\n/unwhitelist <mac>\n"
            "/setquota <mac> <mb>\n/ping <host>\n/backup", "");
    } else {
        bot.sendMessage(chatId, "Unknown command. /help for the list.", "");
    }
}

static void telegramTask(void *) {
    // Everything TLS-related lives in this task, so the slow handshake never
    // stalls the web server, DNS proxy or quota loop.
    WiFiClientSecure secured;
#if TELEGRAM_VERIFY_TLS
    secured.setCACert(TELEGRAM_CERTIFICATE_ROOT);   // the bot token controls this device: verify who we talk to
#else
    secured.setInsecure();
#endif
    String token = settings_getTelegramToken();
    String owner = settings_getTelegramChatId();
    UniversalTelegramBot bot(token, secured);
    bot.longPoll = TELEGRAM_LONG_POLL_S;
    Serial.println("[TG] bot task running");

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TELEGRAM_POLL_MS));
        if (!wifiRepeater_isUpstreamConnected()) continue;
#if TELEGRAM_VERIFY_TLS
        if (time(nullptr) < 1700000000) continue;       // certificate checks need the real time (NTP)
#endif

        int updates = bot.getUpdates(bot.last_message_received + 1);
        while (updates) {
            for (int i = 0; i < updates; i++) {
                if (bot.messages[i].chat_id != owner) continue;   // only the owner may command the device
                handleCommand(bot, bot.messages[i].chat_id, bot.messages[i].text);
            }
            updates = bot.getUpdates(bot.last_message_received + 1);
        }

        char note[170];
        for (int k = 0; k < 3 && owner.length() && notify_take(note, sizeof(note)); k++) bot.sendMessage(owner, note, "");   // alerts

        uint32_t nowEp = (uint32_t)time(nullptr);
        if (nowEp > 1700000000 && tgbackup_due(nowEp)) {
            String note;
            bool ok = runBackup(secured, token, owner, note);
            tgbackup_sent(nowEp, ok, note.c_str());
            Serial.printf("[TG] backup %s (%s)\n", ok ? "sent" : "failed", note.c_str());
        }
    }
}

void telegramBot_init() {
    if (!settings_telegramConfigured()) {
        Serial.println("[TG] no bot token/chat id saved - Telegram disabled");
        return;
    }
    xTaskCreate(telegramTask, "telegram", 12288, nullptr, 1, nullptr);
}
