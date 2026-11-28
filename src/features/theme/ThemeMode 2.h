#pragma once
#include "config.h"
#if WITH_THEME
#include "Mode.h"

class ThemeMode : public DisplayMode {
 public:
  const char* id() const override { return "theme"; }
  uint8_t modeConst() const override { return MODE_THEME; }

  void begin(const Settings& s) override;
  void service(const Settings& s) override;
  void invalidate(const Settings& s) override;
  void wake(const Settings& s) override;

  const String& error() const { return error_; }

  // Kept for compatibility with ThemeWeb.cpp. This personalized build does not
  // keep a parsed .stheme package in heap, so release() is intentionally a no-op.
  static constexpr uint32_t ParseFreeHeap = 6144;
  static constexpr uint32_t ParseLargestBlock = 1536;
  static constexpr uint32_t RequestFreeHeap = 8192;
  static constexpr uint32_t RequestLargestBlock = 3072;
  void release(uint32_t needFree = ParseFreeHeap,
               uint32_t needLargestBlock = ParseLargestBlock) {
    (void)needFree; (void)needLargestBlock;
  }
  void freeForRequest() override {}

 private:

  struct GlucoseData {
    int value = 0;
    int delta = 0;
    char deltaText[12] = "--";
    char direction[20] = "Unknown";
    bool valid = false;
    bool error = false;
    uint32_t lastOkMs = 0;
  };


  void fetchGlucose();

  void render();
  void renderGlucose();

  uint16_t glucoseColor(int value) const;
  int8_t trendArrow() const; // -3..3 trend, 99 unknown
  void drawArrow(int8_t dir, int cx, int cy, uint16_t color);

  uint32_t nextGlucoseMs_ = 0;
  uint32_t lastClockMinute_ = 0xFFFFFFFF;
  bool needRender_ = true;

  GlucoseData glucose_;
  String error_;
};

extern ThemeMode g_themeMode;
#endif
