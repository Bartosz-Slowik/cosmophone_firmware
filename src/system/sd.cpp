#include "sd.h"

#include <Arduino.h>
#include <SD.h>
#include <SPI.h>

namespace sys::sd {

namespace {

constexpr int8_t SD_CS = 42;
constexpr int8_t SD_SCK = 48;
constexpr int8_t SD_MISO = 41;
constexpr int8_t SD_MOSI = 47;
constexpr uint32_t SD_FREQ_HZ = 20000000;

bool mounted = false;

}  // namespace

bool init() {
    if (mounted) return true;

    SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
    if (!SD.begin(SD_CS, SPI, SD_FREQ_HZ, MOUNT_POINT)) {
        Serial0.println("[sd] no card / mount failed");
        return false;
    }

    mounted = true;
    Serial0.printf("[sd] mounted, %llu MB\n", SD.cardSize() / (1024ULL * 1024ULL));
    return true;
}

bool isMounted() { return mounted; }

}  // namespace sys::sd
