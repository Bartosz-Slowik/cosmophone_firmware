#include "system/touch.h"
#include <Wire.h>

namespace sys {
namespace touch {

namespace {

constexpr uint8_t TOUCH_SDA_PIN = 19;
constexpr uint8_t TOUCH_SCL_PIN = 45;
constexpr uint8_t GT911_ADDRESSES[] = {0x5D, 0x14};
constexpr uint16_t GT911_POINT_INFO = 0x814E;
constexpr uint16_t GT911_POINT_DATA = 0x814F;
constexpr uint8_t GT911_DATA_READY = 0x80;
constexpr uint8_t GT911_POINT_COUNT_MASK = 0x0F;
constexpr uint8_t GT911_POINT_SIZE = 7;
constexpr uint8_t GT911_POINT_STRIDE = 8;

bool touchAvailable = false;
bool touchErrorReported = false;
uint8_t touchAddress = 0;
uint8_t touchCount = 0;
Point lastPosition[MAX_TOUCHES] = {};
bool touched[MAX_TOUCHES] = {};
bool justTouched[MAX_TOUCHES] = {};
bool justReleased[MAX_TOUCHES] = {};
uint32_t lastRead = 0;

void reportI2cError(const char *operation) {
    if (!touchErrorReported) {
        Serial0.printf("[error] GT911 I2C %s failed\n", operation);
        touchErrorReported = true;
    }
}

bool readRegister(uint8_t address, uint16_t reg, uint8_t *data, uint8_t size) {
    Wire.beginTransmission(address);
    Wire.write(static_cast<uint8_t>(reg >> 8));
    Wire.write(static_cast<uint8_t>(reg));
    if (Wire.endTransmission(false) != 0) {
        return false;
    }

    if (Wire.requestFrom(address, size, true) != size) {
        while (Wire.available()) {
            Wire.read();
        }
        return false;
    }

    for (uint8_t i = 0; i < size; ++i) {
        const int value = Wire.read();
        if (value < 0) {
            return false;
        }
        data[i] = static_cast<uint8_t>(value);
    }
    return true;
}

bool clearPointStatus() {
    Wire.beginTransmission(touchAddress);
    Wire.write(static_cast<uint8_t>(GT911_POINT_INFO >> 8));
    Wire.write(static_cast<uint8_t>(GT911_POINT_INFO));
    Wire.write(0);
    return Wire.endTransmission() == 0;
}

void readTouch() {
    if (!touchAvailable) {
        touchCount = 0;
        return;
    }

    uint8_t info = 0;
    if (!readRegister(touchAddress, GT911_POINT_INFO, &info, 1)) {
        touchCount = 0;
        reportI2cError("point status read");
        return;
    }

    const uint8_t reportedCount = info & GT911_POINT_COUNT_MASK;
    touchCount = reportedCount > MAX_TOUCHES ? MAX_TOUCHES : reportedCount;
    if ((info & GT911_DATA_READY) == 0) {
        touchErrorReported = false;
        return;
    }

    for (uint8_t i = 0; i < touchCount; ++i) {
        uint8_t point[GT911_POINT_SIZE];
        const uint16_t reg = GT911_POINT_DATA + i * GT911_POINT_STRIDE;
        if (!readRegister(touchAddress, reg, point, sizeof(point))) {
            touchCount = 0;
            reportI2cError("point data read");
            return;
        }

        lastPosition[i] = {
            static_cast<uint16_t>(point[1] | (point[2] << 8)),
            static_cast<uint16_t>(point[3] | (point[4] << 8))
        };
    }

    if (!clearPointStatus()) {
        reportI2cError("point status clear");
        return;
    }
    touchErrorReported = false;
}

}  // namespace

void init() {
    if (!Wire.begin(TOUCH_SDA_PIN, TOUCH_SCL_PIN)) {
        Serial0.println("[error] Could not initialize GT911 I2C bus");
        return;
    }

    uint8_t info = 0;
    for (const uint8_t address : GT911_ADDRESSES) {
        if (readRegister(address, GT911_POINT_INFO, &info, 1)) {
            touchAddress = address;
            touchAvailable = true;
            break;
        }
    }

    if (!touchAvailable) {
        Serial0.println("[error] GT911 not found at I2C address 0x5D or 0x14");
        return;
    }

    Serial0.printf("[info] GT911 found at I2C address 0x%02X\n", touchAddress);
}

void update() {
    readTouch();

    for (int i = 0 ; i < MAX_TOUCHES ; i++) {
        if (touchCount > i) {
            justTouched[i] = !touched[i];
            touched[i] = true;
            justReleased[i] = false;
        }
        else {
            justReleased[i] = touched[i];
            touched[i] = false;
            justTouched[i] = false;
        }   
    }
}

// does not update "just" state
void softUpdate() {
    constexpr uint32_t UPDATE_INTERVAL_MS = 1000 / 60;
    const uint32_t now = millis();
    if (now - lastRead >= UPDATE_INTERVAL_MS) {
        readTouch();
        lastRead = now;
    }
}

bool isTouched(uint8_t num) {
    softUpdate();
    return num < touchCount;
}

uint8_t getTouchCount() {
    return touchCount;
}

bool getTouch(Point &p, uint8_t index) {
    assert(index < 5);
    softUpdate();

    p = lastPosition[index];
    return touchCount > index;
}

bool isJustReleased(uint8_t index) {
    assert(index < 5);
    return justReleased[index];
}

Point getLastPosition(uint8_t index) {
    assert(index < 5);
    return lastPosition[index];
}

}  // namespace touch
}  // namespace sys
