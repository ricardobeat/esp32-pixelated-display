/**
 * LovyanGFX demo — Cheap Yellow Display (ESP32-2432S028R)
 * ILI9341 320x240 SPI (HSPI: SCLK=14, MOSI=13, MISO=12, CS=15, DC=2, BL=21)
 *
 * "Robot eyes" — monochrome white-blue chunky-pixel eyes that glance side to
 * side and blink. Rendered at low resolution into a brightness buffer, then
 * soft-blurred for a glow layer, then both are pushed to the panel as big
 * flat-color blocks (no smoothing) for a retro LED-matrix look.
 */

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

class LGFX_CYD : public lgfx::LGFX_Device {
    lgfx::Panel_ILI9341 _panel;
    lgfx::Bus_SPI       _bus;
    lgfx::Light_PWM     _light;

public:
    LGFX_CYD() {
        {
            auto cfg = _bus.config();
            cfg.spi_host = SPI2_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = 40000000;
            cfg.freq_read  = 16000000;
            cfg.spi_3wire  = false;
            cfg.use_lock   = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = 14;
            cfg.pin_mosi = 13;
            cfg.pin_miso = 12;
            cfg.pin_dc   = 2;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }
        {
            auto cfg = _panel.config();
            cfg.pin_cs   = 15;
            cfg.pin_rst  = -1;
            cfg.pin_busy = -1;
            cfg.memory_width  = 240;
            cfg.memory_height = 320;
            cfg.panel_width   = 240;
            cfg.panel_height  = 320;
            cfg.offset_x      = 0;
            cfg.offset_y      = 0;
            cfg.offset_rotation = 0;
            cfg.dummy_read_pixel = 8;
            cfg.dummy_read_bits  = 1;
            cfg.readable   = true;
            cfg.invert     = false;
            cfg.rgb_order  = false;
            cfg.dlen_16bit = false;
            cfg.bus_shared = true;
            _panel.config(cfg);
        }
        {
            auto cfg = _light.config();
            cfg.pin_bl = 21;
            cfg.invert = false;
            cfg.freq   = 44100;
            cfg.pwm_channel = 7;
            _light.config(cfg);
            _panel.setLight(&_light);
        }
        setPanel(&_panel);
    }
};

static LGFX_CYD display;
static LGFX_Sprite canvas(&display); // off-screen full-res frame buffer to avoid flicker

// ----- low-res "pixel" canvas -----
#define LOW_W 40
#define LOW_H 30
#define SCALE 8   // 40*8 = 320, 30*8 = 240 — exact fit
#define PIXEL_GAP 2
#define BLOCK (SCALE - PIXEL_GAP) // leaves a visible gap between blocks

static uint8_t bufSharp[LOW_H][LOW_W];
static uint8_t bufA[LOW_H][LOW_W];
static uint8_t bufB[LOW_H][LOW_W];
static uint8_t irisMask[LOW_H][LOW_W];

static inline int clampi(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// stamps a filled rounded shape (value 255) into bufSharp.
// clipY: rows above this line are hidden (eyelid lowered from the top).
void stampEye(int left, int top, int w, int h, int radius, int clipY) {
    if (h <= 0 || w <= 0) return;
    int r2 = radius * radius;
    for (int py = top; py < top + h; py++) {
        if (py < 0 || py >= LOW_H) continue;
        if (py < clipY) continue; // covered by eyelid
        for (int px = left; px < left + w; px++) {
            if (px < 0 || px >= LOW_W) continue;
            int rx = clampi(px, left + radius, left + w - 1 - radius);
            int ry = clampi(py, top + radius, top + h - 1 - radius);
            int dx = px - rx;
            int dy = py - ry;
            if (dx * dx + dy * dy <= r2) {
                bufSharp[py][px] = 255;
            }
        }
    }
}

// punches a black iris hole into bufSharp and marks irisMask so the
// compositing pass renders it dark but still lets the halo glow through.
void stampIris(int cx, int cy, int radius, int clipY) {
    int r2 = radius * radius;
    for (int py = cy - radius; py <= cy + radius; py++) {
        if (py < 0 || py >= LOW_H) continue;
        if (py < clipY) continue; // covered by eyelid
        for (int px = cx - radius; px <= cx + radius; px++) {
            if (px < 0 || px >= LOW_W) continue;
            int dx = px - cx;
            int dy = py - cy;
            if (dx * dx + dy * dy <= r2) {
                bufSharp[py][px] = 0;
                irisMask[py][px] = 1;
            }
        }
    }
}

// 3x3 box blur pass, bufIn -> bufOut
void boxBlur(uint8_t in[LOW_H][LOW_W], uint8_t out[LOW_H][LOW_W]) {
    for (int y = 0; y < LOW_H; y++) {
        for (int x = 0; x < LOW_W; x++) {
            int sum = 0, n = 0;
            for (int dy = -1; dy <= 1; dy++) {
                int yy = y + dy;
                if (yy < 0 || yy >= LOW_H) continue;
                for (int dx = -1; dx <= 1; dx++) {
                    int xx = x + dx;
                    if (xx < 0 || xx >= LOW_W) continue;
                    sum += in[yy][xx];
                    n++;
                }
            }
            out[y][x] = sum / n;
        }
    }
}

// white-blue tint color ramp for a given brightness 0-255
uint16_t tintColor(uint8_t v) {
    uint8_t r = (uint16_t)v * 190 / 255;
    uint8_t g = (uint16_t)v * 225 / 255;
    uint8_t b = v;
    return display.color565(r, g, b);
}

// ----- eye animation state -----
static float lookX = 0;        // current horizontal glance offset, cells
static float lookTargetX = 0;
static unsigned long lookHoldUntil = 0;

static float eyelid = 0;             // 0 = fully open, 1 = fully covered
static float eyelidTarget = 0;
static unsigned long eyelidHoldUntil = 0;
static bool eyelidLowered = false;
static unsigned long nextEyelidAt = 0;

const int EYE_D    = 12;  // eye diameter — round eyes
const int EYE_R    = EYE_D / 2;
const int IRIS_R   = 3;
const int EYE_GAP  = 5;
const int EYES_CY  = LOW_H / 2;

void updateLook(unsigned long now) {
    if (now > lookHoldUntil) {
        // pick a new glance target: left, center, or right
        int choices[] = { -3, 0, 3, 0, -2, 2 };
        lookTargetX = choices[random(0, 6)];
        lookHoldUntil = now + random(900, 1800);
    }
    lookX += (lookTargetX - lookX) * 0.12f;
}

// randomly lowers the eyelid (clipping the top of the eye) then lifts it
// again — covers everything from a quick full blink to a lazy half-lid droop.
void updateEyelid(unsigned long now) {
    if (!eyelidLowered) {
        eyelidTarget = 0;
        if (now >= nextEyelidAt) {
            eyelidLowered = true;
            eyelidTarget = random(30, 101) / 100.0f; // 0.30 .. 1.00
            eyelidHoldUntil = now + random(80, 300);
        }
    } else if (now >= eyelidHoldUntil) {
        eyelidLowered = false;
        eyelidTarget = 0;
        nextEyelidAt = now + random(2000, 6000);
    }
    eyelid += (eyelidTarget - eyelid) * 0.35f; // snappy ease
}

void drawEyesFrame() {
    memset(bufSharp, 0, sizeof(bufSharp));
    memset(irisMask, 0, sizeof(irisMask));

    int offset = (int)lroundf(lookX);
    int top = EYES_CY - EYE_D / 2;
    int clipY = top + (int)(EYE_D * eyelid); // eyelid drops from the top

    int totalW = EYE_D * 2 + EYE_GAP;
    int leftEyeX = (LOW_W - totalW) / 2 + offset;
    int rightEyeX = leftEyeX + EYE_D + EYE_GAP;

    stampEye(leftEyeX, top, EYE_D, EYE_D, EYE_R, clipY);
    stampEye(rightEyeX, top, EYE_D, EYE_D, EYE_R, clipY);

    stampIris(leftEyeX + EYE_D / 2, top + EYE_D / 2, IRIS_R, clipY);
    stampIris(rightEyeX + EYE_D / 2, top + EYE_D / 2, IRIS_R, clipY);

    // build glow: blur the sharp buffer a few times, dimmed
    boxBlur(bufSharp, bufA);
    boxBlur(bufA, bufB);
    boxBlur(bufB, bufA);
    boxBlur(bufA, bufB); // bufB now = soft halo

    canvas.fillScreen(TFT_BLACK);
    for (int y = 0; y < LOW_H; y++) {
        for (int x = 0; x < LOW_W; x++) {
            uint8_t glow = (uint8_t)((uint16_t)bufB[y][x] * 70 / 100);
            uint8_t v = irisMask[y][x] ? glow : max(bufSharp[y][x], glow); // iris stays dark but still catches the halo
            if (v == 0) continue; // already cleared to black above
            canvas.fillRect(x * SCALE, y * SCALE, BLOCK, BLOCK, tintColor(v));
        }
    }
    canvas.pushSprite(0, 0); // single atomic blit — no tearing/flicker
}

void setup() {
    Serial.begin(115200);
    delay(300);
    Serial.println("\n--- LovyanGFX robot eyes demo ---");
    randomSeed(analogRead(34));

    display.init();
    display.setRotation(1); // 320x240 landscape, USB on right
    display.setBrightness(200);
    display.fillScreen(TFT_BLACK);

    // 8bpp (not 16bpp) keeps the frame buffer at 76.8KB instead of 153.6KB —
    // this board has no PSRAM and a 16bpp full-screen sprite fails to allocate.
    canvas.setColorDepth(8);
    if (!canvas.createSprite(320, 240)) {
        Serial.println("[ERR] failed to allocate frame buffer sprite");
    }

    unsigned long now = millis();
    lookHoldUntil = now;
    nextEyelidAt = now + random(1500, 4000);
}

void loop() {
    unsigned long now = millis();

    updateLook(now);
    updateEyelid(now);
    drawEyesFrame();

    delay(33); // ~30fps
}
