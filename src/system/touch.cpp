#include "touch.h"
#include <Wire.h>

namespace sys {
namespace touch {

// Minimal GT911 reader. INT/RST aren't wired on this board, and the controller's
// factory config (480x480, native orientation) is used as-is.
namespace {

constexpr uint8_t  GT911_ADDR       = 0x5D;
constexpr uint8_t  GT911_SDA        = 19;
constexpr uint8_t  GT911_SCL        = 45;
constexpr uint32_t GT911_I2C_HZ     = 400000;
constexpr uint16_t GT911_POINT_INFO = 0x814E;
constexpr uint16_t GT911_POINT_1    = 0x814F;
constexpr uint8_t  GT911_POINT_SIZE = 8;

struct Gt911 {
    uint8_t touches = 0;
    Point points[MAX_TOUCHES] = {};

    void begin() {
        Wire.begin(GT911_SDA, GT911_SCL, GT911_I2C_HZ);
    }

    void read() {
        uint8_t info;
        if (!readRegs(GT911_POINT_INFO, &info, 1)) {
            return;
        }
        // Bit 7 = new data ready; otherwise keep the previous state.
        if (!(info & 0x80)) {
            return;
        }
        uint8_t count = info & 0x0F;
        if (count > MAX_TOUCHES) {
            count = MAX_TOUCHES;
        }
        for (uint8_t i = 0; i < count; i++) {
            uint8_t d[7];
            if (!readRegs(GT911_POINT_1 + i * GT911_POINT_SIZE, d, sizeof(d))) {
                return;
            }
            points[i] = {(uint16_t)(d[1] | (d[2] << 8)), (uint16_t)(d[3] | (d[4] << 8))};
        }
        touches = count;
        writeReg(GT911_POINT_INFO, 0);
    }

private:
    static bool readRegs(uint16_t reg, uint8_t *buf, uint8_t len) {
        Wire.beginTransmission(GT911_ADDR);
        Wire.write(reg >> 8);
        Wire.write(reg & 0xFF);
        if (Wire.endTransmission() != 0) {
            return false;
        }
        if (Wire.requestFrom(GT911_ADDR, len) != len) {
            return false;
        }
        for (uint8_t i = 0; i < len; i++) {
            buf[i] = Wire.read();
        }
        return true;
    }

    static void writeReg(uint16_t reg, uint8_t val) {
        Wire.beginTransmission(GT911_ADDR);
        Wire.write(reg >> 8);
        Wire.write(reg & 0xFF);
        Wire.write(val);
        Wire.endTransmission();
    }
};

Gt911 touch;

}  // namespace

static bool touched[MAX_TOUCHES]       = {false, false, false, false, false};
static bool justTouched[MAX_TOUCHES]   = {false, false, false, false, false};
static bool justReleased[MAX_TOUCHES]  = {false, false, false, false, false};
static Point lastPosition[MAX_TOUCHES] = {{0,0}, {0,0}, {0,0}, {0,0}, {0,0}};
static uint64_t lastRead = 0;;


constexpr uint8_t MAX_UPDATE_PER_SEC = 60;

void init() {
    touch.begin();
}

void update() {
    touch.read();

    for (int i = 0 ; i < MAX_TOUCHES ; i++) {
        if (touch.touches > i) {
            lastPosition[i] = touch.points[i];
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
    if (lastRead + 1000 / MAX_UPDATE_PER_SEC < millis() ){
        touch.read();
        lastRead = millis();
    }
    for (int i = 0 ; i < touch.touches ; i++) {
        lastPosition[i] = touch.points[i];
    }
}

bool isTouched(uint8_t num) {
    softUpdate();
    return num < touch.touches;
}

uint8_t getTouchCount() {
    return touch.touches;
}

bool getTouch(Point &p, uint8_t index) {
    assert(index < 5);
    softUpdate();

    p = lastPosition[index];
    return touch.touches > index;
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
