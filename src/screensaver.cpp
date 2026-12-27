#include "screensaver.h"
#include "config.h"
#include "store.h"
#include <SD_MMC.h>
#include <esp_heap_caps.h>

extern const uint8_t kScreensaverBuiltin[5000];

namespace {
const int kBytes = 5000;
uint8_t* s_custom = nullptr;
bool s_tried = false;
bool s_usingSD = false;

void loadOnce() {
  if (s_tried) return;
  s_tried = true;
  if (!sdReady()) return;
  File f = SD_MMC.open(String(SD_ROOT) + "screensaver.bin", FILE_READ);
  if (!f || f.isDirectory()) { if (f) f.close(); return; }
  if (f.size() != kBytes) {
    Serial.printf("[ss] screensaver.bin size %u != 5000, ignored\n", (unsigned)f.size());
    f.close();
    return;
  }
  if (!s_custom) {
    s_custom = (uint8_t*)(psramFound() ? heap_caps_malloc(kBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                                      : malloc(kBytes));
  }
  if (!s_custom) { f.close(); return; }
  int n = f.read(s_custom, kBytes);
  f.close();
  if (n == kBytes) {
    s_usingSD = true;
    Serial.println("[ss] loaded /screensaver.bin");
  }
}
}  // namespace

void screensaverReload() {
  s_tried = false;
  s_usingSD = false;
}

bool screensaverUsingSD() {
  loadOnce();
  return s_usingSD;
}

void screensaverRender(Canvas& c) {
  loadOnce();
  const uint8_t* img = (s_usingSD && s_custom) ? s_custom : kScreensaverBuiltin;
  c.fillScreen(0);
  c.drawBitmap(0, 0, img, SCR_W, SCR_H, 1);
}
