#include "wifi.h"

#include "userconfig.h"

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <algorithm>
#include <cstring>
#include <ctime>

namespace sys::wifi {

namespace {

constexpr char TIMEZONE[] = "CET-1CEST,M3.5.0,M10.5.0/3";  // Europe/Warsaw, with DST
constexpr uint32_t CONNECT_TIMEOUT_MS = 15000;
constexpr uint32_t RETRY_INTERVAL_MS = 30000;   // between auto-connect attempts while disconnected
constexpr uint32_t RECONNECT_GRACE_MS = 5000;   // let the driver's own auto-reconnect try first
constexpr uint32_t POLL_MS = 100;
constexpr time_t VALID_TIME = 1700000000;       // anything after Nov 2023 means NTP has run

constexpr char NVS_NAMESPACE[] = "wifi";

struct Credentials {
    char ssid[MAX_SSID_LEN + 1];
    char pass[MAX_PASS_LEN + 1];
};

// Everything below is guarded by `lock`.
SemaphoreHandle_t lock = nullptr;
Credentials saved[MAX_SAVED];  // most recently used first
size_t savedCount = 0;
Status current;
Network results[MAX_SCAN_RESULTS];
size_t resultCount = 0;
uint32_t resultGeneration = 0;
bool scanning = false;
// Requests from the UI, handled by the task.
bool scanRequested = false;
bool connectRequested = false;
Credentials pending;
bool disconnectRequested = false;

TaskHandle_t task = nullptr;

struct Guard {
    Guard() { xSemaphoreTake(lock, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(lock); }
};

void wakeTask() {
    if (task) xTaskNotifyGive(task);
}

// ---- Saved networks (NVS) -------------------------------------------------------------------

void keyFor(char *key, char kind, size_t i) {
    key[0] = kind;
    key[1] = (char)('0' + i);
    key[2] = '\0';
}

void loadSaved() {
    Preferences prefs;
    savedCount = 0;
    if (!prefs.begin(NVS_NAMESPACE, true)) return;  // namespace doesn't exist yet
    const size_t n = std::min<size_t>(prefs.getUChar("n", 0), MAX_SAVED);
    for (size_t i = 0; i < n; i++) {
        char key[3];
        keyFor(key, 's', i);
        prefs.getString(key, saved[savedCount].ssid, sizeof(saved[savedCount].ssid));
        keyFor(key, 'p', i);
        prefs.getString(key, saved[savedCount].pass, sizeof(saved[savedCount].pass));
        if (saved[savedCount].ssid[0]) savedCount++;
    }
    prefs.end();
}

void storeSaved() {
    Preferences prefs;
    if (!prefs.begin(NVS_NAMESPACE, false)) {
        Serial0.println("[wifi] can't open NVS to save networks");
        return;
    }
    prefs.clear();
    prefs.putUChar("n", (uint8_t)savedCount);
    for (size_t i = 0; i < savedCount; i++) {
        char key[3];
        keyFor(key, 's', i);
        prefs.putString(key, saved[i].ssid);
        keyFor(key, 'p', i);
        prefs.putString(key, saved[i].pass);
    }
    prefs.end();
}

int findSaved(const char *ssid) {
    for (size_t i = 0; i < savedCount; i++) {
        if (strcmp(saved[i].ssid, ssid) == 0) return (int)i;
    }
    return -1;
}

// Saves (or moves) a network to the front of the list. Caller holds the lock.
void remember(const char *ssid, const char *pass) {
    Credentials entry;
    strlcpy(entry.ssid, ssid, sizeof(entry.ssid));
    strlcpy(entry.pass, pass, sizeof(entry.pass));
    const int existing = findSaved(ssid);
    const size_t shiftEnd = existing >= 0 ? (size_t)existing : std::min(savedCount, MAX_SAVED - 1);
    for (size_t i = shiftEnd; i > 0; i--) saved[i] = saved[i - 1];
    saved[0] = entry;
    if (existing < 0 && savedCount < MAX_SAVED) savedCount++;
    storeSaved();
}

// One-time import of the network saved by the old firmware in userconfig.bin.
void migrateUserConfig() {
    sys::userconfig::UserConfig &config = sys::userconfig::userConfig();
    config.wifi_ssid[sizeof(config.wifi_ssid) - 1] = '\0';
    config.wifi_pass[sizeof(config.wifi_pass) - 1] = '\0';
    if (savedCount > 0 || config.wifi_ssid[0] == '\0') return;
    remember(config.wifi_ssid, config.wifi_pass);
    Serial0.printf("[wifi] imported saved network '%s'\n", config.wifi_ssid);
}

// ---- Background task ------------------------------------------------------------------------

void setState(State state, const char *ssid) {
    Guard g;
    current.state = state;
    strlcpy(current.ssid, ssid, sizeof(current.ssid));
    if (state != State::CONNECTED) current.rssi = 0;
}

void onEvent(WiFiEvent_t event, WiFiEventInfo_t) {
    if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
        // (Re)start SNTP on every connection; the clock may have drifted or never been set.
        configTzTime(TIMEZONE, "time.cloudflare.com", "time.google.com", "pool.ntp.org");
    }
    wakeTask();
}

void doScan() {
    {
        Guard g;
        scanning = true;
    }
    const int n = WiFi.scanNetworks(false, true);
    Network found[MAX_SCAN_RESULTS];
    size_t count = 0;

    for (int i = 0; i < n; i++) {
        const String ssid = WiFi.SSID(i);
        if (ssid.length() == 0 || ssid.length() > MAX_SSID_LEN) continue;
        const int8_t rssi = (int8_t)WiFi.RSSI(i);

        // Keep the strongest access point per SSID.
        Network *same = nullptr;
        for (size_t j = 0; j < count; j++) {
            if (strcmp(found[j].ssid, ssid.c_str()) == 0) same = &found[j];
        }
        if (same) {
            same->rssi = std::max(same->rssi, rssi);
            continue;
        }
        if (count == MAX_SCAN_RESULTS) {
            Network *weakest = std::min_element(found, found + count,
                                                [](const Network &a, const Network &b) { return a.rssi < b.rssi; });
            if (weakest->rssi >= rssi) continue;
            same = weakest;
        } else {
            same = &found[count++];
        }
        strlcpy(same->ssid, ssid.c_str(), sizeof(same->ssid));
        same->rssi = rssi;
        same->secured = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    }
    WiFi.scanDelete();
    std::sort(found, found + count, [](const Network &a, const Network &b) { return a.rssi > b.rssi; });

    Guard g;
    for (size_t i = 0; i < count; i++) found[i].saved = findSaved(found[i].ssid) >= 0;
    std::copy(found, found + count, results);
    resultCount = count;
    resultGeneration++;
    scanning = false;
}

bool newConnectRequest() {
    Guard g;
    return connectRequested;
}

// Blocks this task (never the UI) until connected, failed, or timed out.
bool tryConnect(const Credentials &net, bool userInitiated) {
    setState(State::CONNECTING, net.ssid);
    WiFi.disconnect(false, false);
    WiFi.begin(net.ssid, net.pass);

    const uint32_t start = millis();
    while (millis() - start < CONNECT_TIMEOUT_MS) {
        if (WiFi.status() == WL_CONNECTED) {
            setState(State::CONNECTED, net.ssid);
            Serial0.printf("[wifi] connected to '%s', IP %s\n", net.ssid, WiFi.localIP().toString().c_str());
            return true;
        }
        // An explicit request from the user wins over a background attempt.
        if (!userInitiated && newConnectRequest()) break;
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
    WiFi.disconnect(false, false);
    setState(userInitiated ? State::FAILED : State::IDLE, net.ssid);
    Serial0.printf("[wifi] couldn't connect to '%s'\n", net.ssid);
    return false;
}

// Picks the strongest saved network in range (or the most recent one, which may be hidden).
bool autoConnect() {
    doScan();
    Credentials best;
    {
        Guard g;
        if (savedCount == 0) return false;
        int pick = -1;
        for (size_t i = 0; i < resultCount && pick < 0; i++) {
            if (results[i].saved) pick = findSaved(results[i].ssid);  // results are strongest first
        }
        best = saved[pick >= 0 ? pick : 0];
    }
    return tryConnect(best, false);
}

void taskMain(void *) {
    WiFi.persistent(false);  // credentials live in our own NVS namespace
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.onEvent(onEvent);

    uint32_t nextAuto = 0;
    while (true) {
        bool doConnect, doScanNow, doDisconnect;
        Credentials request;
        size_t knownNetworks;
        {
            Guard g;
            doConnect = connectRequested;
            doScanNow = scanRequested;
            doDisconnect = disconnectRequested;
            request = pending;
            connectRequested = scanRequested = disconnectRequested = false;
            knownNetworks = savedCount;
        }
        const uint32_t now = millis();

        if (doDisconnect) {
            WiFi.disconnect(false, false);
            setState(State::IDLE, "");
            nextAuto = now + RETRY_INTERVAL_MS;
        }
        if (doConnect) {
            if (tryConnect(request, true)) {
                Guard g;
                remember(request.ssid, request.pass);
                for (size_t i = 0; i < resultCount; i++) {
                    if (strcmp(results[i].ssid, request.ssid) == 0) results[i].saved = true;
                }
                resultGeneration++;
            } else {
                nextAuto = millis() + RETRY_INTERVAL_MS;  // keep the failure visible for a while
            }
            continue;
        }
        if (doScanNow) {
            doScan();
            continue;
        }

        if (WiFi.status() == WL_CONNECTED) {
            Guard g;
            if (current.state != State::CONNECTED) {
                // Reconnected by the driver on its own.
                current.state = State::CONNECTED;
                strlcpy(current.ssid, WiFi.SSID().c_str(), sizeof(current.ssid));
            }
            current.rssi = (int8_t)WiFi.RSSI();
        } else {
            State state;
            {
                Guard g;
                state = current.state;
            }
            if (state == State::CONNECTED) {
                Serial0.println("[wifi] connection lost");
                setState(State::IDLE, "");
                nextAuto = now + RECONNECT_GRACE_MS;
            } else if (knownNetworks > 0 && (int32_t)(now - nextAuto) >= 0) {
                if (!autoConnect()) nextAuto = millis() + RETRY_INTERVAL_MS;
                continue;
            }
        }

        // Sleep until a request or Wi-Fi event arrives, re-checking the link now and then.
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    }
}

}  // namespace

void init() {
    if (task) return;
    lock = xSemaphoreCreateMutex();
    {
        Guard g;
        loadSaved();
        migrateUserConfig();
    }
    xTaskCreatePinnedToCore(taskMain, "wifi_mgr", 6144, nullptr, 2, &task, 0);
}

Status status() {
    Guard g;
    return current;
}

bool isConnected() {
    Guard g;
    return current.state == State::CONNECTED;
}

bool timeValid() {
    return time(nullptr) > VALID_TIME;
}

void requestScan() {
    {
        Guard g;
        scanRequested = true;
    }
    wakeTask();
}

bool scanInProgress() {
    Guard g;
    return scanning || scanRequested;
}

uint32_t scanGeneration() {
    Guard g;
    return resultGeneration;
}

size_t scanResults(Network *out, size_t capacity) {
    Guard g;
    const size_t n = std::min(capacity, resultCount);
    std::copy(results, results + n, out);
    return n;
}

void connect(const char *ssid, const char *password) {
    if (!ssid || !ssid[0]) return;
    {
        Guard g;
        strlcpy(pending.ssid, ssid, sizeof(pending.ssid));
        strlcpy(pending.pass, password ? password : "", sizeof(pending.pass));
        connectRequested = true;
        current.state = State::CONNECTING;
        strlcpy(current.ssid, ssid, sizeof(current.ssid));
    }
    wakeTask();
}

void forget(const char *ssid) {
    {
        Guard g;
        const int i = findSaved(ssid);
        if (i < 0) return;
        for (size_t j = i; j + 1 < savedCount; j++) saved[j] = saved[j + 1];
        savedCount--;
        storeSaved();
        for (size_t j = 0; j < resultCount; j++) {
            if (strcmp(results[j].ssid, ssid) == 0) results[j].saved = false;
        }
        resultGeneration++;
        if (strcmp(current.ssid, ssid) == 0) disconnectRequested = true;
    }
    wakeTask();
}

bool isSaved(const char *ssid) {
    Guard g;
    return findSaved(ssid) >= 0;
}

bool savedPassword(const char *ssid, char *out, size_t capacity) {
    Guard g;
    const int i = findSaved(ssid);
    if (out && capacity) strlcpy(out, i >= 0 ? saved[i].pass : "", capacity);
    return i >= 0;
}

}  // namespace sys::wifi
