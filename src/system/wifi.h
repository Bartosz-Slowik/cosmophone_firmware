#pragma once

#include <stddef.h>
#include <stdint.h>

// Wi-Fi manager. Everything runs in a background task on core 0, so no call here blocks the UI:
// it auto-connects to the strongest saved network, reconnects after drops, scans on request, and
// re-syncs the clock over NTP on every connection.
namespace sys::wifi {

constexpr size_t MAX_SSID_LEN = 32;
constexpr size_t MAX_PASS_LEN = 64;
constexpr size_t MAX_SAVED = 8;
constexpr size_t MAX_SCAN_RESULTS = 24;

enum class State : uint8_t {
    IDLE,        // no saved network in range, or nothing saved
    CONNECTING,
    CONNECTED,
    FAILED,      // last explicit connect() failed (wrong password, out of range, ...)
};

struct Status {
    State state = State::IDLE;
    char ssid[MAX_SSID_LEN + 1] = "";  // network being connected to / connected / failed
    int8_t rssi = 0;                   // dBm, when connected
};

struct Network {
    char ssid[MAX_SSID_LEN + 1];
    int8_t rssi;
    bool secured;
    bool saved;
};

/// Starts the background manager. Call once at boot.
void init();

Status status();
bool isConnected();

/// True once NTP has set the system clock (needed for HTTPS certificate checks).
bool timeValid();

/// Starts a scan; results arrive asynchronously (see scanGeneration()).
void requestScan();
bool scanInProgress();
/// Increments every time new scan results are available.
uint32_t scanGeneration();
/// Copies the latest scan results, strongest first. Returns the count.
size_t scanResults(Network *out, size_t capacity);

/// Connects in the background. The network is saved (as most recently used) only if it connects.
void connect(const char *ssid, const char *password);
/// Removes a saved network; disconnects if it's the current one.
void forget(const char *ssid);
bool isSaved(const char *ssid);
/// Saved password for `ssid` (empty if unknown). Returns false if not saved.
bool savedPassword(const char *ssid, char *out, size_t capacity);

}  // namespace sys::wifi
