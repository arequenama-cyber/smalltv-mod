#include "ThemeMode.h"
#if WITH_THEME
#include "Clock.h"
#include "Gfx.h"
#include "Platform.h"
#include "ThemeDataClient.h"
#include <Arduino_GFX_Library.h>
#include <font/glcdfont.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

// Nightscout Glucose v10.1 uses the ordinary package loader, renderer and
// bounded asynchronous HTTP client. These derived values are scoped to its
// theme ID only. No changes to the stock age, retry or web-upload logic.
namespace {
const char* nightscoutValue(const std::vector<smalltv::ThemeValue>& values,
                           const char* key) {
  for (const auto& v : values) if (v.key == key) return v.value.c_str();
  return "";
}

bool nightscoutNumber(const char* raw, double& value) {
  if (!raw || !*raw) return false;
  char* end = nullptr;
  value = std::strtod(raw, &end);
  return end != raw && *end == '\0' && std::isfinite(value);
}

int nightscoutTrend(const char* direction) {
  // Frame 0 is unknown. Use the actual CGM direction, never infer from delta.
  static const char* const names[] = {"DoubleDown", "SingleDown", "FortyFiveDown",
                                    "Flat", "FortyFiveUp", "SingleUp", "DoubleUp"};
  for (int i = 0; i < 7; ++i)
    if (std::strcmp(direction, names[i]) == 0) return i + 1;
  return 0;
}

bool nightscoutSet(std::vector<smalltv::ThemeValue>& values,
                   const char* key, const char* value) {
  for (auto& v : values) {
    if (v.key != key) continue;
    if (v.value == value) return false;
    v.value = value;
    return true;
  }
  values.push_back({key, value});
  return true;
}

bool nightscoutDisplayValues(std::vector<smalltv::ThemeValue>& values,
                             int fetchAgeMinutes, bool lastFetchOk,
                             bool clockValid, double nowMillis) {
  // A fresh HTTP response is not proof of a fresh sensor reading: compare
  // the actual CGM timestamp (bgnow.mills) against the synchronized UTC clock.
  // Unknown time, failed requests, missing values and stale/future readings
  // fail closed; the manifest hides both the number and the trend.
  double bg = 0, stamp = 0, delta = 0, deltaStamp = 0;
  const bool validBg = nightscoutNumber(nightscoutValue(values, "ns.bg"), bg)
      && bg >= 40 && bg <= 999 && std::floor(bg) == bg;
  const bool validStamp = nightscoutNumber(nightscoutValue(values, "ns.mills"), stamp)
      && stamp >= 1000000000000.0 && std::floor(stamp) == stamp;
  const bool fresh = lastFetchOk && clockValid && std::isfinite(nowMillis)
      && fetchAgeMinutes >= 0 && fetchAgeMinutes < 2 && validBg && validStamp
      && nowMillis - stamp >= -60000.0 && nowMillis - stamp <= 600000.0;
  const int trend = fresh ? nightscoutTrend(nightscoutValue(values, "ns.direction")) : 0;
  char trendText[2] = {char('0' + trend), '\0'};
  char deltaText[12] = "--";
  // Nightscout's delta.mgdl is an integer in mg/dL even if its web UI is set
  // to mmol/L. Require the delta to refer to the displayed reading.
  if (fresh && nightscoutNumber(nightscoutValue(values, "ns.delta"), delta)
      && delta >= -999 && delta <= 999 && std::floor(delta) == delta
      && nightscoutNumber(nightscoutValue(values, "ns.deltaMills"), deltaStamp)
      && std::fabs(deltaStamp - stamp) <= 1000.0) {
    std::snprintf(deltaText, sizeof(deltaText), "%+d", static_cast<int>(delta));
  }
  // All reads above finish before writes: adding a key may reallocate values.
  bool changed = nightscoutSet(values, "ns.fresh", fresh ? "1" : "0");
  if (nightscoutSet(values, "ns.trendCode", trendText)) changed = true;
  if (nightscoutSet(values, "ns.deltaText", deltaText)) changed = true;
  return changed;
}
} // namespace

ThemeMode g_themeMode;
namespace {
// Adapts the portable engine's Display interface to this device's actual
// panel: glyphColumn() reads the built-in font from flash (PROGMEM), and
// row() applies the usual panel color tint before handing the row to the
// GFX driver. yield() every 16 rows keeps a large dirty region from starving
// WiFi/other tasks during a long render.
class Panel : public smalltv::Display {
 public:
  uint8_t glyphColumn(uint8_t c, uint8_t col) const override {
    return pgm_read_byte(font + unsigned(c) * 5 + col);
  }
  void row(int x, int y, const uint16_t* pixels, int count) override {
    uint16_t tinted[240];
    for (int i = 0; i < count; ++i) tinted[i] = gfxTint(pixels[i]);
    gfxDev()->draw16bitRGBBitmap(x, y, tinted, count, 1);
    if ((y & 15) == 15) yield();
  }
};
// What a load needs before it starts: a package parse (ThemeMode.h). A failed
// allocation mid-load restarts the ESP8266, so a load that would not fit
// waits instead.
constexpr uint32_t LoadFreeHeap = ThemeMode::ParseFreeHeap;
constexpr uint32_t LoadLargestBlock = ThemeMode::ParseLargestBlock;
const char* const WaitingForMemory = "Waiting for free memory";
}
void ThemeMode::begin(const Settings&) {
  LittleFS.mkdir("/themes");
  // An interrupted install leaves its staging file behind; boot is the one
  // point it is safe to remove without racing a request in progress.
  LittleFS.remove("/themes/.upload");
}
// Drops every bit of state for the currently loaded theme -- the open
// package/file, any in-flight or fetched data, and the engine itself -- so
// the next service() call starts a clean load from scratch.
void ThemeMode::unload() {
  dataRequests_.cancel();
  dataRequests_.take();
  package_.reset();
  file_.reset();
  dataNextMs_.clear();
  dataTries_.clear();
  dataValues_.clear();
  dataAges_.reset(0);
  dataCursor_ = 0;
  engine_.setValues({});
  engine_.setTheme(smalltv::Theme{}, millis());
  loadedId_ = "";
  attempted_ = messageDrawn_ = keepData_ = false;
  error_ = "";
}
void ThemeMode::release(uint32_t needFree, uint32_t needLargestBlock) {
  if (!package_ || (ESP.getFreeHeap() >= needFree && platformMaxFreeBlock() >= needLargestBlock)) return;
  // A fetch in flight is dropped; its source is still due, so the reload
  // fetches it again.
  dataRequests_.cancel();
  dataRequests_.take();
  package_.reset();
  file_.reset();
  engine_.setValues({});
  engine_.setTheme(smalltv::Theme{}, millis());
  attempted_ = messageDrawn_ = false;
  keepData_ = true;
}
// Collects a finished fetch (if any) and, with at most one request in flight
// at a time, starts the next source whose interval has elapsed, round-robin
// over sources so no single slow/failing one starves the others.
void ThemeMode::refreshData() {
  const auto& sources = engine_.theme().data;
  // The "<source>.age" values (DataAges): move the ages on, and a fetch that
  // just ended sets or leaves its source's age. millis() only; no wall clock.
  dataAges_.tick(millis());
  bool changed = false;
  if (auto result = dataRequests_.take()) {
    // A success merges its values into the running set and sets the age to 0.
    changed = smalltv::collectFetch(*result, dataAges_, dataValues_);
    // Schedule from completion, preserving the interval even for slow sources.
    // A failure is tried again sooner (1, 2, 4, 8 minutes, never beyond the
    // interval); a success returns to the interval.
    dataNextMs_[result->index] = millis() + smalltv::fetchWaitMs(sources[result->index].interval, result->success, dataTries_[result->index]);
  }
  // The ages change once a minute. The engine gets the values only when they
  // changed: a fetch's new values, or a new age.
  if (dataAges_.publish(sources, dataValues_)) changed = true;
  if (engine_.theme().id == "nightscout-glucose-v10" && sources.size() == 1 && sources[0].id == "ns") {
    const bool lastFetchOk = !dataTries_.empty() && dataTries_[0] == 1
        && WiFi.status() == WL_CONNECTED;
    const bool clockValid = platformTimeValid();
    const double nowMillis = clockValid ? static_cast<double>(time(nullptr)) * 1000.0 : 0.0;
    if (nightscoutDisplayValues(dataValues_, dataAges_.minutes(0), lastFetchOk, clockValid, nowMillis))
      changed = true;
  }
  if (changed) engine_.setValues(dataValues_);
  if (sources.empty() || dataRequests_.busy() || WiFi.status() != WL_CONNECTED) return;
  // Scan forward from `dataCursor_` for the first source that is due (an
  // unscheduled one always is), start it, and advance the cursor past it --
  // so a source that just fired goes to the back of the round-robin queue.
  for (size_t offset = 0; offset < sources.size(); ++offset) {
    size_t i = (dataCursor_ + offset) % sources.size();
    if (!smalltv::fetchDue(dataTries_[i], dataNextMs_[i], millis())) continue;
    auto request = dataRequests_.start(sources[i], i);
    // A fetch refused for lack of memory counts as a failure: it ends here and
    // the take() above collects it on the next call.
    if (!startThemeDataFetch(request)) request->finish(false);
    smalltv::fetchStarted(dataTries_[i]);
    dataCursor_ = (i + 1) % sources.size();
    break;
  }
}
#if defined(SMALLTV_ESP32_PRO)
bool ThemeMode::nightscoutBridge(char* output, size_t capacity) {
  // Read only the active primary theme's cached data; never initiate a fetch.
  if (!package_ || engine_.theme().id != "nightscout-glucose-v10" ||
      engine_.theme().data.size() != 1 || engine_.theme().data[0].id != "ns" ||
      engine_.theme().data[0].url.compare(0, 8, "https://") != 0 ||
      dataTries_.empty() || dataTries_[0] != 1 || WiFi.status() != WL_CONNECTED ||
      !platformTimeValid() || dataAges_.minutes(0) < 0 || dataAges_.minutes(0) >= 2)
    return false;
  double bg = 0, stamp = 0, delta = 0, deltaStamp = 0;
  const double now = static_cast<double>(time(nullptr)) * 1000.0;
  if (!nightscoutNumber(nightscoutValue(dataValues_, "ns.bg"), bg) ||
      bg < 40 || bg > 999 || std::floor(bg) != bg ||
      !nightscoutNumber(nightscoutValue(dataValues_, "ns.mills"), stamp) ||
      stamp < 1000000000000.0 || std::floor(stamp) != stamp ||
      now - stamp < -60000.0 || now - stamp > 600000.0) return false;
  const char* direction = nightscoutValue(dataValues_, "ns.direction");
  if (!nightscoutTrend(direction)) direction = "Unknown";
  const bool hasDelta = nightscoutNumber(nightscoutValue(dataValues_, "ns.delta"), delta) &&
      delta >= -999 && delta <= 999 && std::floor(delta) == delta &&
      nightscoutNumber(nightscoutValue(dataValues_, "ns.deltaMills"), deltaStamp) &&
      std::fabs(deltaStamp - stamp) <= 1000.0;
  // Strings preserve epoch milliseconds across JSON decoders.
  char deltaJson[64] = "null";
  if (hasDelta) std::snprintf(deltaJson, sizeof(deltaJson),
      "{\"mgdl\":%d,\"times\":{\"recent\":\"%.0f\"}}", static_cast<int>(delta), deltaStamp);
  const int count = std::snprintf(output, capacity,
      "{\"bgnow\":{\"last\":%d,\"mills\":\"%.0f\"},\"delta\":%s,\"direction\":{\"value\":\"%s\"}}",
      static_cast<int>(bg), stamp, deltaJson, direction);
  return count > 0 && static_cast<size_t>(count) < capacity;
}
#endif
// Called when the theme should be redrawn from scratch, e.g. when a
// notification overlay just finished. Switches to a different theme by
// unloading first; otherwise leaves the loaded package alone and only marks
// the engine's next update() as a full repaint.
void ThemeMode::invalidate(const Settings& s) {
  const bool onScreen = s.mode == MODE_THEME || (s.mode == MODE_CAROUSEL && s.carouselTheme);
  if (loadedId_ != s.themeId || !onScreen) unload();
  // A failed load may be retried after installation or settings changes.
  if (!package_) attempted_ = false;
  engine_.invalidate();
  messageDrawn_ = false;
}
// Per-frame entry point: loads the selected theme at most once per selection
// (via `attempted_`, so a failed load is not retried every call -- only on
// the next invalidate()/selection change), then renders it. `attempted_` and
// `loadedId_` together are the load state machine; everything past the load
// block runs every call once a package is open.
void ThemeMode::service(const Settings& s) {
  if (loadedId_ != s.themeId) {
    unload();
    loadedId_ = s.themeId;
  }
  // A web request, or the buffers of its reply, can briefly hold the heap a
  // load needs; the load then waits, checked again every frame.
  const bool loadFits = ESP.getFreeHeap() >= LoadFreeHeap && platformMaxFreeBlock() >= LoadLargestBlock;
  if (!attempted_ && !loadFits && error_ != WaitingForMemory) {
    error_ = WaitingForMemory;
    messageDrawn_ = false;
  }
  if (!attempted_ && loadFits) {
    attempted_ = true;
    std::string error;
    smalltv::Theme theme;
    if (!smalltv::validId(s.themeId.c_str())) error = "Select an installed theme";
    else {
      file_.reset(new ThemeFile);
      if (!file_->open("/themes/" + s.themeId + ".stheme")) error = "Theme file not found";
      else {
        package_.reset(new smalltv::Package(*file_));
        if (!package_->load(theme, error)) package_.reset();
        else if (theme.id != s.themeId.c_str()) {
          error = "Theme ID mismatch";
          package_.reset();
        }
      }
    }
    if (!error.empty()) {
      error_ = error.c_str();
      package_.reset();
      file_.reset();
    } else {
      // After a release the same package loads again, so its sources match.
      if (!keepData_ || dataNextMs_.size() != theme.data.size()) {
        dataNextMs_.assign(theme.data.size(), 0);
        dataTries_.assign(theme.data.size(), 0);
        dataValues_.clear();
        // Only a spec 2 theme can use "<source>.age"; a spec 1 theme gets none.
        dataAges_.reset(theme.data.size(), theme.spec >= 2);
        dataCursor_ = 0;
      }
      engine_.setTheme(std::move(theme), millis());
      engine_.setValues(dataValues_);
      error_ = "";
    }
  }
  if (!package_) {
    if (!messageDrawn_) {
      gfxMessage("THEMES", error_.c_str(), C_WHITE);
      messageDrawn_ = true;
    }
    return;
  }
  refreshData();
  tm t{};
  bool valid = clockNow(t);
  Panel panel;
  engine_.setLanguage(smalltv::languageFromCode(s.clock.lang.c_str()));
  auto dirty = engine_.update(millis(), valid ? &t : nullptr);
  // A render failure (a corrupt or truncated asset read mid-frame) is treated
  // like a load failure: drop the package and show an error rather than
  // risk repeatedly failing on every subsequent frame.
  if (!smalltv::render(engine_, dirty, *package_, panel)) {
    dataRequests_.cancel();
    dataRequests_.take();
    error_ = "Could not read theme asset";
    package_.reset();
    file_.reset();
    messageDrawn_ = false;
  }
}
#endif
