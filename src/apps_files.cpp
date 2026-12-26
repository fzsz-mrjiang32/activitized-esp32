#include "apps.h"
#include "ui.h"
#include "config.h"
#include "store.h"
#include "audio.h"
#include "keyboard.h"
#include <stdio.h>

static bool isTextFile(const String& n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".txt") || l.endsWith(".md") || l.endsWith(".log") ||
         l.endsWith(".cfg") || l.endsWith(".ini") || l.endsWith(".csv") ||
         l.endsWith(".json");
}

static bool isMp3(const String& n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".mp3");
}

static String parentOf(const String& dir) {
  if (dir == SD_MOUNT || dir.length() <= (int)strlen(SD_MOUNT)) return String(SD_MOUNT);
  int i = dir.lastIndexOf('/');
  if (i < (int)strlen(SD_MOUNT)) return String(SD_MOUNT);
  return dir.substring(0, i);
}

static String joinPath(const String& dir, const String& name) {
  if (dir.endsWith("/")) return dir + name;
  return dir + "/" + name;
}

static void formatSize(uint32_t sz, char* out, size_t n) {
  if (sz >= 1024UL * 1024UL) snprintf(out, n, "%luM", (unsigned long)((sz + 1024UL * 512UL) / (1024UL * 1024UL)));
  else if (sz >= 1024UL) snprintf(out, n, "%luk", (unsigned long)((sz + 511UL) / 1024UL));
  else snprintf(out, n, "%luB", (unsigned long)sz);
}

// ================================ Files ================================
enum FileMode : uint8_t { FM_LIST, FM_TEXT };

struct FilesState {
  FileMode mode = FM_LIST;
  String cwd = SD_MOUNT;
  SdEntry entries[32];
  int n = 0;
  int first = 0;
  String textTitle;
  String text;
  String notice;
  ScrollView view;
  bool needWrap = false;
};

static const int FL_ROWS = 6;
static const int FL_Y0 = 40;
static const int FL_RH = 24;

static void filesLoadDir(FilesState* s, const String& dir) {
  s->cwd = dir;
  s->n = 0;
  s->first = 0;
  if (!sdReady()) return;
  if (dir != SD_MOUNT) {
    s->entries[s->n].name = "..";
    s->entries[s->n].isDir = true;
    s->entries[s->n].size = 0;
    s->n++;
  }
  SdEntry tmp[30];
  int k = sdList(dir, tmp, 30);
  for (int i = 0; i < k && s->n < 32; i++) s->entries[s->n++] = tmp[i];
  if (s->n == (dir != SD_MOUNT ? 1 : 0)) s->notice = "(empty)";
  else s->notice = "";
}

static void* filesCreate() {
  FilesState* s = new FilesState();
  filesLoadDir(s, SD_MOUNT);
  return s;
}

static void filesDestroy(void* p) { delete (FilesState*)p; }

static void filesOpenText(FilesState* s, const String& path, const String& title) {
  s->textTitle = title;
  s->text = "";
  if (!sdReadText(path, s->text, 12000)) s->text = "(read failed)";
  if (s->text.length() == 0) s->text = "(empty file)";
  s->mode = FM_TEXT;
  s->view.reset();
  s->needWrap = true;
}

static void filesDraw(void* p, Canvas& c) {
  FilesState* s = (FilesState*)p;
  c.fillScreen(0);

  if (s->mode == FM_TEXT) {
    uiTitle(c, uiEllipsize(c, s->textTitle, 186, &FreeSans9pt7b).c_str());
    if (s->needWrap) {
      s->view.wrap(c, s->text, 180, &FreeSans9pt7b);
      s->needWrap = false;
    }
    // 重画标题（wrap 里改过字体）
    s->view.draw(c, 8, 40, 184, 144, 14, &FreeSans9pt7b);
    uiCenter(c, SCR_W / 2, 190, "BOOT/PWR scroll  2xBOOT back", nullptr, 1);
    return;
  }

  // 列表模式
  String path = s->cwd;
  if (path.startsWith(SD_MOUNT)) path = path.substring(strlen(SD_MOUNT));
  if (path.length() == 0) path = "/";
  String title = String("Files ") + path;
  uiTitle(c, uiEllipsize(c, title, 188, &FreeSans9pt7b).c_str());

  if (!sdReady()) {
    uiCenter(c, SCR_W / 2, 100, "No SD card", &FreeSans12pt7b);
    uiCenter(c, SCR_W / 2, 124, "insert card & reboot", &FreeSans9pt7b);
    return;
  }
  if (s->n == 0) {
    uiCenter(c, SCR_W / 2, 90, s->notice.length() ? s->notice.c_str() : "(empty)",
             &FreeSans9pt7b);
    return;
  }

  for (int i = 0; i < FL_ROWS; i++) {
    int idx = s->first + i;
    if (idx >= s->n) break;
    const SdEntry& en = s->entries[idx];
    int y = FL_Y0 + i * FL_RH;
    // 小图标
    if (en.isDir) {
      c.fillRect(10, y + 4, 12, 10, 1);
      c.fillRect(10, y + 1, 6, 4, 1);
      c.drawLine(14, y + 1, 16, y + 4, 0);
    } else {
      c.drawRect(11, y + 1, 10, 13, 1);
      c.drawLine(13, y + 5, 19, y + 5, 1);
      c.drawLine(13, y + 9, 19, y + 9, 1);
    }
    String name = en.name;
    if (en.isDir && name != "..") name += "/";
    String shown = uiEllipsize(c, name, 136, &FreeSans9pt7b);
    uiText(c, 28, y + 15, shown.c_str(), &FreeSans9pt7b);
    if (!en.isDir) {
      char sz[12];
      formatSize(en.size, sz, sizeof(sz));
      int16_t w = uiTextW(c, sz, &FreeSans9pt7b);
      uiText(c, 192 - w, y + 15, sz, &FreeSans9pt7b);
    }
    c.drawLine(8, y + FL_RH - 2, 192, y + FL_RH - 2, 1);
  }
  // 滚动条
  if (s->n > FL_ROWS) {
    int trackY = FL_Y0, trackH = FL_ROWS * FL_RH;
    c.drawRect(195, trackY, 3, trackH, 1);
    int th = trackH * FL_ROWS / s->n;
    if (th < 8) th = 8;
    int maxFirst = s->n - FL_ROWS;
    int ty = trackY + (trackH - th) * s->first / maxFirst;
    c.fillRect(195, ty, 3, th, 1);
  }
  uiCenter(c, SCR_W / 2, 190, "BOOT/PWR scroll  2xBOOT back", nullptr, 1);
}

static bool filesTapList(FilesState* s, int16_t x, int16_t y) {
  if (!sdReady()) return false;
  if (y < FL_Y0 || y >= FL_Y0 + FL_ROWS * FL_RH) return false;
  int row = (y - FL_Y0) / FL_RH;
  int idx = s->first + row;
  if (idx < 0 || idx >= s->n) return false;
  SdEntry en = s->entries[idx];
  if (en.isDir) {
    filesLoadDir(s, en.name == ".." ? parentOf(s->cwd) : joinPath(s->cwd, en.name));
    return true;
  }
  String full = joinPath(s->cwd, en.name);
  if (isMp3(en.name)) {
    musicPlay(full.c_str());
    mgr.push(&musicApp);
    return true;
  }
  if (isTextFile(en.name)) {
    filesOpenText(s, full, en.name);
    return true;
  }
  // 其他文件：也按文本预览（最多 12KB，控制字符会被过滤）
  filesOpenText(s, full, en.name);
  return true;
}

static bool filesEvent(void* p, const Event& e) {
  FilesState* s = (FilesState*)p;
  if (e.type == Event::BACK) {
    if (s->mode == FM_TEXT) {
      s->mode = FM_LIST;
      return true;
    }
    if (s->cwd != SD_MOUNT) {
      filesLoadDir(s, parentOf(s->cwd));
      return true;
    }
    return false;
  }
  if (e.type == Event::SWIPE) {
    if (s->mode == FM_TEXT) {
      s->view.scrollBy(e.dy < 0 ? 3 : -3);
    } else {
      int step = e.dy < 0 ? 3 : -3;
      int maxFirst = s->n > FL_ROWS ? s->n - FL_ROWS : 0;
      s->first = constrain(s->first + step, 0, maxFirst);
    }
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    int dir = (e.type == Event::KEY) ? 1 : -1;   // BOOT 下翻，PWR 上翻
    if (s->mode == FM_TEXT) {
      s->view.scrollBy(dir * 5);
    } else {
      int step = dir * 3;
      int maxFirst = s->n > FL_ROWS ? s->n - FL_ROWS : 0;
      s->first = constrain(s->first + step, 0, maxFirst);
    }
    return true;
  }
  if (e.type == Event::TAP) {
    if (s->mode == FM_TEXT) {
      s->view.scrollBy(e.y > 128 ? 4 : -4);
      return true;
    }
    return filesTapList(s, e.x, e.y);
  }
  return false;
}

const App filesApp = {
  "files", filesCreate, filesDestroy, nullptr, nullptr,
  filesDraw, filesEvent, 0
};

// ================================ Reader ================================
struct ReaderState {
  ScrollView view;
  String text;
  bool wrapped = false;
};

static const char* kReaderFallback =
    "Welcome to the e-Paper Reader!\n\n"
    "This screen shows long text that you can scroll. Put your own text at "
    "/sdcard/readme.txt and reopen this app.\n\n"
    "How to scroll:\n"
    "- Swipe up / down anywhere on the text\n"
    "- BOOT click: page down, PWR click: page up\n"
    "- BOOT double click: go back\n\n"
    "Other SD card content:\n"
    "- totp.txt: Authenticator tokens, one per line\n"
    "  Example: GitHub:JBSWY3DPEHPK3PXP\n"
    "  Or otpauth://totp/Issuer?secret=... links\n"
    "- notes.txt: editable in the Notes app\n"
    "- *.mp3: shown in the Music app\n\n"
    "WiFi & Time:\n"
    "Open the WiFi app, scan, pick your network and type the password on the "
    "on-screen keyboard (swipe to move highlight, tap screen center to select, "
    "BOOT click = select, PWR click = backspace). Once connected the clock "
    "syncs with NTP and the RTC is updated, so time survives power off.\n\n"
    "Power:\n"
    "Hold the PWR button for 1.5 seconds to shut down. When running on "
    "battery the power latch is released and the board turns off completely.\n\n"
    "The weather is not implemented yet, but WiFi and NTP are ready for "
    "future extensions such as weather, RSS or calendar sync.\n";

static void* readerCreate() {
  ReaderState* s = new ReaderState();
  String t;
  if (sdReady() && sdReadText(String(SD_MOUNT) + "/readme.txt", t, 12000) && t.length() > 0) {
    s->text = t;
  } else {
    s->text = kReaderFallback;
  }
  return s;
}

static void readerDestroy(void* p) { delete (ReaderState*)p; }

static void readerDraw(void* p, Canvas& c) {
  ReaderState* s = (ReaderState*)p;
  c.fillScreen(0);
  uiTitle(c, "Reader");
  if (!s->wrapped) {
    s->view.wrap(c, s->text, 180, &FreeSans9pt7b);
    s->wrapped = true;
    uiTitle(c, "Reader");
  }
  s->view.draw(c, 8, 40, 184, 144, 14, &FreeSans9pt7b);
  uiCenter(c, SCR_W / 2, 191, "BOOT/PWR or swipe: scroll", nullptr, 1);
}

static bool readerEvent(void* p, const Event& e) {
  ReaderState* s = (ReaderState*)p;
  if (e.type == Event::SWIPE) {
    s->view.scrollBy(e.dy < 0 ? 3 : -3);
    return true;
  }
  if (e.type == Event::TAP) {
    s->view.scrollBy(e.y > 118 ? 5 : -5);
    return true;
  }
  if (e.type == Event::KEY)  { s->view.scrollBy(5);  return true; }
  if (e.type == Event::KEY2) { s->view.scrollBy(-5); return true; }
  return false;
}

const App readerApp = {
  "reader", readerCreate, readerDestroy, nullptr, nullptr,
  readerDraw, readerEvent, 0
};

// ================================ Notes ================================
static String s_notesFallback;

struct NotesState {
  String text;
  ScrollView view;
  bool wrapped = false;
  SoftKeyboard kb;
};

static void* notesCreate() {
  NotesState* s = new NotesState();
  String t;
  if (sdReady() && sdReadText(String(SD_MOUNT) + "/notes.txt", t, 4000)) {
    s->text = t;
  } else if (s_notesFallback.length()) {
    s->text = s_notesFallback;
  } else {
    s->text = "Tap to edit this note.\nThe on-screen keyboard supports letters, numbers and symbols.\nSaved to /sdcard/notes.txt";
  }
  // 去掉末尾换行避免多出空行
  s->text.trim();
  return s;
}

static void notesDestroy(void* p) { delete (NotesState*)p; }

static void notesDraw(void* p, Canvas& c) {
  NotesState* s = (NotesState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) {
    s->kb.draw(c);
    return;
  }
  uiTitle(c, "Notes");
  if (!s->wrapped) {
    s->view.wrap(c, s->text, 180, &FreeSans9pt7b);
    s->wrapped = true;
    uiTitle(c, "Notes");
  }
  s->view.draw(c, 8, 40, 184, 138, 14, &FreeSans9pt7b);
  uiCenter(c, SCR_W / 2, 190, "tap: edit   swipe: scroll", nullptr, 1);
}

static bool notesEvent(void* p, const Event& e) {
  NotesState* s = (NotesState*)p;
  if (e.type == Event::BACK) {
    if (s->kb.isOpen()) {
      s->kb.close();
      return true;
    }
    return false;
  }
  if (s->kb.isOpen()) {
    int r = 0;
    if (e.type == Event::TAP)        r = s->kb.handleTap(e.x, e.y);
    else if (e.type == Event::SWIPE) r = s->kb.handleSwipe(e.dx, e.dy);
    else if (e.type == Event::KEY)   r = s->kb.handleConfirm();     // BOOT 单击
    else if (e.type == Event::KEY2)  r = s->kb.handleBackspace();   // PWR 短按
    else return false;
    if (r == 2) {
      s->text = String(s->kb.text());
      s->kb.close();
      s->wrapped = false;
      if (s->text.length() == 0) s->text = " ";
      bool ok = sdReady() && sdWriteText(String(SD_MOUNT) + "/notes.txt", s->text);
      if (!ok) s_notesFallback = s->text;
      return true;
    }
    return r == 1;
  }
  if (e.type == Event::SWIPE) {
    s->view.scrollBy(e.dy < 0 ? 3 : -3);
    return true;
  }
  if (e.type == Event::KEY)  { s->view.scrollBy(4);  return true; }
  if (e.type == Event::KEY2) { s->view.scrollBy(-4); return true; }
  if (e.type == Event::TAP) {
    String one = s->text;
    one.replace("\n", " ");
    s->kb.open("EDIT NOTE", one.c_str(), 60, false);
    return true;
  }
  return false;
}

const App notesApp = {
  "notes", notesCreate, notesDestroy, nullptr, nullptr,
  notesDraw, notesEvent, 0
};
