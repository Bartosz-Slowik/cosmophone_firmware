#pragma once

#include <stddef.h>
#include <stdint.h>

namespace sys::wifi {

constexpr size_t MAX_SCAN_NETWORKS = 32;
constexpr size_t MAX_SSID_LENGTH = 32;

struct AccessPoint {
    char ssid[MAX_SSID_LENGTH + 1];
    int32_t rssi;
    bool secured;
    bool name_too_long;
};

enum class ScanStatus {
    RUNNING,
    COMPLETE,
    FAILED,
};

void beginSavedConnection();
bool connect(const char *ssid, const char *password, uint32_t timeout_ms);
bool isConnected();
bool startTimeSync();
bool startScan();
ScanStatus pollScan(AccessPoint *networks, size_t capacity, size_t &count);

}  // namespace sys::wifi
