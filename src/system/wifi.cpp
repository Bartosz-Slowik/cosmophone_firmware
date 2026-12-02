#include "system/wifi.h"

#include "system/userconfig.h"

#include <Arduino.h>
#include <WiFi.h>
#include <atomic>
#include <cstring>

namespace sys::wifi {
namespace {

std::atomic<bool> ntp_configured{false};
bool wifi_event_handler_registered = false;

void startNtpSync() {
    if (ntp_configured.exchange(true)) {
        return;
    }

    Serial0.println("[info] Starting background NTP synchronization");
    configTime(0, 0, "time.cloudflare.com", "time.google.com", "pool.ntp.org");
}

void handleWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t) {
    if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
        Serial0.println("[info] Wi-Fi connected; starting NTP sync");
        startNtpSync();
    }
}

void registerWiFiEventHandler() {
    if (wifi_event_handler_registered) {
        return;
    }

    WiFi.onEvent(handleWiFiEvent);
    wifi_event_handler_registered = true;
}

}  // namespace

void beginSavedConnection() {
    registerWiFiEventHandler();

    sys::userconfig::UserConfig &config = sys::userconfig::userConfig();
    config.wifi_ssid[sizeof(config.wifi_ssid) - 1] = '\0';
    config.wifi_pass[sizeof(config.wifi_pass) - 1] = '\0';
    if (config.wifi_ssid[0] == '\0') {
        Serial0.println("[info] No saved Wi-Fi network; skipping startup connection");
        return;
    }

    Serial0.println("[info] Connecting to saved Wi-Fi network at startup");
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(config.wifi_ssid, config.wifi_pass);

    constexpr uint32_t STARTUP_CONNECT_TIMEOUT_MS = 8000;
    const uint32_t started_at = millis();
    while (WiFi.status() != WL_CONNECTED &&
           static_cast<uint32_t>(millis() - started_at) <
               STARTUP_CONNECT_TIMEOUT_MS) {
        delay(100);
    }

    if (WiFi.status() == WL_CONNECTED) {
        Serial0.print("[info] Startup Wi-Fi connected; IP ");
        Serial0.println(WiFi.localIP());
    } else {
        Serial0.println(
            "[warning] Startup Wi-Fi is still connecting; auto-reconnect is enabled");
    }
}

bool connect(const char *ssid, const char *password, uint32_t timeout_ms) {
    if (ssid == nullptr || ssid[0] == '\0' || password == nullptr) {
        Serial0.println("[error] Wi-Fi connection requires an SSID and password buffer");
        return false;
    }

    registerWiFiEventHandler();
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(ssid, password);

    const uint32_t started_at = millis();
    while (WiFi.status() != WL_CONNECTED &&
           static_cast<uint32_t>(millis() - started_at) < timeout_ms) {
        delay(100);
    }

    if (WiFi.status() == WL_CONNECTED) {
        return true;
    }

    WiFi.disconnect(false, false);
    return false;
}

bool isConnected() {
    return WiFi.status() == WL_CONNECTED;
}

bool startTimeSync() {
    if (!isConnected()) {
        Serial0.println("[warning] Cannot start NTP sync while Wi-Fi is disconnected");
        return false;
    }

    startNtpSync();
    return true;
}

bool startScan() {
    WiFi.mode(WIFI_STA);
    WiFi.scanDelete();
    if (WiFi.scanNetworks(true, true) == WIFI_SCAN_FAILED) {
        Serial0.println("[error] Could not start Wi-Fi network scan");
        return false;
    }
    return true;
}

ScanStatus pollScan(AccessPoint *networks, size_t capacity, size_t &count) {
    count = 0;
    if (networks == nullptr || capacity == 0) {
        Serial0.println("[error] Wi-Fi scan requires a non-empty result buffer");
        return ScanStatus::FAILED;
    }

    const int16_t scan_result = WiFi.scanComplete();
    if (scan_result == WIFI_SCAN_RUNNING) {
        return ScanStatus::RUNNING;
    }
    if (scan_result < 0) {
        Serial0.println("[error] Wi-Fi network scan failed");
        WiFi.scanDelete();
        return ScanStatus::FAILED;
    }

    for (int16_t i = 0; i < scan_result; ++i) {
        const String ssid = WiFi.SSID(static_cast<uint8_t>(i));
        if (ssid.length() == 0) {
            continue;
        }

        size_t existing = count;
        for (size_t j = 0; j < count; ++j) {
            if (strcmp(networks[j].ssid, ssid.c_str()) == 0) {
                existing = j;
                break;
            }
        }

        const int32_t rssi = WiFi.RSSI(static_cast<uint8_t>(i));
        if (existing < count) {
            if (rssi > networks[existing].rssi) {
                networks[existing].rssi = rssi;
            }
            continue;
        }

        size_t destination = count;
        if (count == capacity) {
            destination = 0;
            for (size_t j = 1; j < count; ++j) {
                if (networks[j].rssi < networks[destination].rssi) {
                    destination = j;
                }
            }
            if (rssi <= networks[destination].rssi) {
                continue;
            }
        } else {
            ++count;
        }

        AccessPoint &network = networks[destination];
        const size_t copy_length =
            ssid.length() < MAX_SSID_LENGTH ? ssid.length() : MAX_SSID_LENGTH;
        memcpy(network.ssid, ssid.c_str(), copy_length);
        network.ssid[copy_length] = '\0';
        network.rssi = rssi;
        network.secured =
            WiFi.encryptionType(static_cast<uint8_t>(i)) != WIFI_AUTH_OPEN;
        network.name_too_long = ssid.length() >= sizeof(network.ssid) - 1;
    }

    for (size_t i = 0; i < count; ++i) {
        for (size_t j = i + 1; j < count; ++j) {
            if (networks[j].rssi > networks[i].rssi) {
                const AccessPoint temporary = networks[i];
                networks[i] = networks[j];
                networks[j] = temporary;
            }
        }
    }

    WiFi.scanDelete();
    return ScanStatus::COMPLETE;
}

}  // namespace sys::wifi
