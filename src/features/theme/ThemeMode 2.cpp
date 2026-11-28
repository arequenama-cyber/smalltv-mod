#include "ThemeMode.h"
#if WITH_THEME

#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <ArduinoJson.h>
#include <math.h>
#include <time.h>
#include <string.h>

#include "Platform.h"
#include "Gfx.h"

ThemeMode g_themeMode;

namespace {
constexpr uint32_t GLUCOSE_REFRESH_MS = 30000UL;

const char* NIGHTSCOUT_URL =
  "https://elisa-nightscout.onrender.com/api/v2/properties/bgnow,delta,direction";


bool getJson(const char* url, JsonDocument& doc, String& error) {
  if (WiFi.status() != WL_CONNECTED) {
    error = "WiFi offline";
    return false;
  }

  SecureClient client;
  client.setInsecure();

  HTTPClient http;
  http.setTimeout(7000);
#if defined(SMALLTV_FAMILY_ESP32)
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
#endif
  if (!http.begin(client, url)) {
    error = "connect failed";
    return false;
  }

  const int code = http.GET();
  if (code < 200 || code >= 300) {
    error = "HTTP " + String(code);
    http.end();
    return false;
  }

  DeserializationError e = deserializeJson(doc, http.getStream());
  http.end();
  if (e) {
    error = "JSON parse failed";
    return false;
  }
  error = "";
  return true;
}

void printAt(Arduino_GFX* gfx, const char* text, int x, int y,
             uint8_t size, uint16_t color) {
  gfx->setTextSize(size);
  gfx->setTextColor(color);
  gfx->setCursor(x, y);
  gfx->print(text);
}

void centered(Arduino_GFX* gfx, const char* text, int y,
              uint8_t size, uint16_t color) {
  (void)gfx;
  gfxDrawCentered(text, y, size, color);
}

bool localNow(struct tm& t) {
  if (!platformTimeValid()) return false;
  time_t now = time(nullptr);
  localtime_r(&now, &t);
  return true;
}
} // namespace

void ThemeMode::begin(const Settings&) {
  nextGlucoseMs_ = millis();
  lastClockMinute_ = 0xFFFFFFFF;
  needRender_ = true;
  error_ = "";
}

void ThemeMode::invalidate(const Settings&) {
  nextGlucoseMs_ = millis();
  needRender_ = true;
}

void ThemeMode::wake(const Settings&) {
  needRender_ = true;
}

void ThemeMode::service(const Settings&) {
  const uint32_t now = millis();

  if ((int32_t)(now - nextGlucoseMs_) >= 0) {
    nextGlucoseMs_ = now + GLUCOSE_REFRESH_MS;
    fetchGlucose();
  }

  if (platformTimeValid()) {
    const uint32_t minute = (uint32_t)(time(nullptr) / 60);
    if (minute != lastClockMinute_) {
      lastClockMinute_ = minute;
      needRender_ = true;
    }
  }

  if (needRender_) {
    render();
    needRender_ = false;
  }
}

void ThemeMode::fetchGlucose() {
  JsonDocument doc;
  String err;
  if (!getJson(NIGHTSCOUT_URL, doc, err)) {
    glucose_.error = true;
    error_ = "Nightscout: " + err;
    needRender_ = true;
    return;
  }

  JsonVariantConst v = doc["bgnow"]["last"];
  if (v.isNull()) {
    glucose_.error = true;
    error_ = "Nightscout: bgnow.last missing";
    needRender_ = true;
    return;
  }

  glucose_.value = v.as<int>();
  glucose_.delta = doc["delta"]["mgdl"] | 0;

  String dtext = doc["delta"]["display"] | "";
  if (!dtext.length()) dtext = String(glucose_.delta >= 0 ? "+" : "") + String(glucose_.delta);
  strlcpy(glucose_.deltaText, dtext.c_str(), sizeof(glucose_.deltaText));

  String direction = doc["direction"]["value"] | "Unknown";
  strlcpy(glucose_.direction, direction.c_str(), sizeof(glucose_.direction));

  glucose_.valid = true;
  glucose_.error = false;
  glucose_.lastOkMs = millis();
  error_ = "";
  needRender_ = true;
}

uint16_t ThemeMode::glucoseColor(int v) const {
  // Preserve the visual ranges used by the current working .stheme.
  if (v < 70) return C_RED;
  if (v < 79) return C_BLUE;
  if (v <= 140) return C_GREEN;
  if (v <= 180) return C_YELLOW;
  return C_RED;
}

int8_t ThemeMode::trendArrow() const {
  const char* d = glucose_.direction;
  if (!strcmp(d, "DoubleUp")) return 3;
  if (!strcmp(d, "SingleUp")) return 2;
  if (!strcmp(d, "FortyFiveUp")) return 1;
  if (!strcmp(d, "Flat")) return 0;
  if (!strcmp(d, "FortyFiveDown")) return -1;
  if (!strcmp(d, "SingleDown")) return -2;
  if (!strcmp(d, "DoubleDown")) return -3;
  return 99; // Unknown: do not imply stable glucose.
}

void ThemeMode::drawArrow(int8_t dir, int cx, int cy, uint16_t color) {
  Arduino_GFX* gfx = gfxDev();
  if (!gfx) return;
  gfx->fillRect(cx - 29, cy - 25, 59, 51, C_BLACK);
  if (dir == 99) { printAt(gfx, "?", cx - 9, cy - 12, 3, color); return; }
  const int count = (dir == 3 || dir == -3) ? 2 : 1;
  const int dx = (dir == 0) ? 100 : ((dir == 1 || dir == -1) ? 71 : 0);
  const int dy = (dir == 0) ? 0 : (dir > 0 ? -1 : 1) * (dx ? 71 : 100);
  for (int i = 0; i < count; ++i) {
    const int x = cx + (count == 2 ? (i == 0 ? -12 : 12) : 0);
    // Draw only the selected arrow, using a solid thick shaft and triangle.
    const int tx = x + dx * 20 / 100, ty = cy + dy * 20 / 100;
    const int bx = tx - dx * 12 / 100, by = ty - dy * 12 / 100;
    const int sx = x - dx * 18 / 100, sy = cy - dy * 18 / 100;
    for (int w = -2; w <= 2; ++w) {
      const int ox = (int)lroundf(-dy * w / 100.0f), oy = (int)lroundf(dx * w / 100.0f);
      gfx->drawLine(sx + ox, sy + oy, bx + ox, by + oy, color);
    }
    const int px = -dy * 9 / 100, py = dx * 9 / 100;
    gfx->fillTriangle(tx, ty, bx + px, by + py, bx - px, by - py, color);
  }
}

void ThemeMode::render() { renderGlucose(); }

void ThemeMode::renderGlucose() {
  Arduino_GFX* gfx = gfxDev();
  if (!gfx) return;
  gfx->fillScreen(C_BLACK);

  centered(gfx, "GLUCOSA", 7, 2, C_GRAY);

  if (!glucose_.valid || glucose_.error) {
    centered(gfx, "--", 64, 6, C_WHITE);
    centered(gfx, glucose_.error ? "sense dades" : "carregant...", 142, 2, C_GRAY);
  } else {
  char value[8];
  snprintf(value, sizeof(value), "%d", glucose_.value);
  const uint16_t vc = glucoseColor(glucose_.value);
  centered(gfx, value, 42, gfxFitSize(value, 230, 7), vc);
  centered(gfx, "mg/dL", 113, 2, C_GRAY);

  printAt(gfx, glucose_.deltaText, 34, 156, 3, C_WHITE);
  if (!glucose_.error) drawArrow(trendArrow(), 174, 170, C_WHITE);
  }

  struct tm t{};
  if (localNow(t)) {
    static const char* const days[] = {"DG", "DL", "DT", "DC", "DJ", "DV", "DS"};
    char date[12], hm[8];
    strftime(date, sizeof(date), "%d/%m", &t);
    strftime(hm, sizeof(hm), "%H:%M", &t);
    printAt(gfx, days[t.tm_wday], 12, 216, 2, C_GRAY);
    printAt(gfx, date, 78, 216, 2, C_GRAY);
    printAt(gfx, hm, 165, 216, 2, C_WHITE);
  }

  if (glucose_.error) {
    gfx->fillCircle(6, 6, 3, C_RED);

  }
}

#endif
