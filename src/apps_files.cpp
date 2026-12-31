#include "apps.h"
#include "ui.h"
#include "config.h"
#include "store.h"
#include "audio.h"
#include "keyboard.h"
#include <stdio.h>

static bool isMp3(const String& n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".mp3");
}

static bool isElf(const String& n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".elf");
}

static bool isSshKey(const String& n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".pem") || l.endsWith(".key") || l.endsWith(".id_rsa") ||
         l == "id_ed25519" || l == "id_rsa" || l == "id_ecdsa";
}

static bool matchPickFilter(const String& name, const String& filter) {
  if (filter.length() == 0) return true;
  String low = name; low.toLowerCase();
  String f = filter; f.toLowerCase();
  int p = 0;
  while (p < f.length()) {
    int c = f.indexOf(',', p);
    if (c < 0) c = f.length();
    String ext = f.substring(p, c);
    ext.trim();
    if (ext.length() && low.endsWith(ext)) return true;
    p = c + 1;
  }
  return false;
}

// 选择模式保存在 FilesState.pickMode，由 filesOnIntent 根据 Intent 设置；
// 结果统一通过 mgr.finish(IntentResult) 回传，不再使用跨 App 全局变量。
static String s_pickFilter;   // 通用文件选择的扩展名过滤（逗号分隔，可空）

static String parentOf(const String& dir) {
  if (dir == SD_ROOT || dir.length() <= 1) return String(SD_ROOT);
  int i = dir.lastIndexOf('/');
  if (i <= 0) return String(SD_ROOT);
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
enum FileMode : uint8_t { FM_LIST, FM_TEXT, FM_ACTIONS, FM_EDIT };

struct FilesState {
  FileMode mode = FM_LIST;
  uint8_t pickMode = 0;   // 0=浏览 1=选密钥 2=选推送文件 3=通用选择
  String cwd = SD_ROOT;
  SdEntry entries[32];
  int n = 0;
  int first = 0;
  String textTitle;
  String text;
  String notice;
  String hint;   // 瞬时底部提示（如页面栈满导致打开失败），任意按键/触摸后清除
  ScrollView view;
  bool needWrap = false;
  // 操作列表
  String actTarget;
  bool actIsDir = false;
  String actLabels[6];
  int actCount = 0, actSel = 0;
  bool confirmDelete = false;
  // 编辑
  String editPath;
  bool renameMode = false;
  SoftKeyboard kb;
};

static bool fileSelecting(const FilesState* s) { return s->pickMode != 0; }
static void filesOpenText(FilesState* s, const String& path, const String& title);

static const int FL_ROWS = 6;
static const int FL_Y0 = 33;
static const int FL_RH = 24;
static const int ACT_Y0 = 40, ACT_RH = 24, ACT_MAX = 6;

static void filesLoadDir(FilesState* s, const String& dir) {
  s->cwd = dir;
  s->n = 0;
  s->first = 0;
  s->notice = "";
  if (!sdReady()) return;
  if (dir != SD_ROOT) {
    s->entries[s->n].name = "..";
    s->entries[s->n].isDir = true;
    s->entries[s->n].size = 0;
    s->n++;
  }
  SdEntry tmp[30];
  int k = sdList(dir, tmp, 30);
  for (int i = 0; i < k && s->n < 32; i++) {
    if (s->pickMode == 1 && !tmp[i].isDir && !isSshKey(tmp[i].name)) continue;
    if (s->pickMode == 3 && !tmp[i].isDir && !matchPickFilter(tmp[i].name, s_pickFilter)) continue;
    s->entries[s->n++] = tmp[i];
  }
  if (s->n == (dir != SD_ROOT ? 1 : 0)) s->notice = "（空目录）";
}

static void* filesCreate() {
  FilesState* s = new FilesState();
  filesLoadDir(s, SD_ROOT);
  return s;
}

// 标准 Intent 入口：选择文件 / 编辑文本 / 查看文本
static void filesOnIntent(void* p, const Intent& intent) {
  FilesState* s = (FilesState*)p;
  if (intent.action == IA_PICK_KEY) {
    s->pickMode = 1;
    s->mode = FM_LIST;
    s_pickFilter = "";
    filesLoadDir(s, SD_ROOT);
  } else if (intent.action == IA_PICK_PUSH) {
    s->pickMode = 2;
    s->mode = FM_LIST;
    s_pickFilter = "";
    filesLoadDir(s, SD_ROOT);
  } else if (intent.action == IA_PICK_FILE) {
    s->pickMode = 3;
    s->mode = FM_LIST;
    s_pickFilter = intent.extra;
    filesLoadDir(s, SD_ROOT);
  } else if (intent.action == IA_EDIT && intent.data.length()) {
    if (isElf(intent.data)) {
      // 原生 ELF 绝不进文本编辑器，统一交确认运行页
      if (!mgr.startActivity(Intent(IA_OPEN, "elfrun", intent.data))) s->hint = "无法打开运行页";
      return;
    }
    s->pickMode = 0;
    s->textTitle = intent.data.substring(intent.data.lastIndexOf('/') + 1);
    s->text = "";
    if (!sdReadText(intent.data, s->text, 12000)) s->text = "（读取失败）";
    if (s->text.length() == 0) s->text = "（空文件）";
    s->editPath = intent.data;
    s->renameMode = false;
    s->mode = FM_EDIT;
    s->kb.open(s->textTitle.c_str(), s->text.c_str(), 120, false);
  } else if (intent.action == IA_VIEW && intent.data.length()) {
    if (isElf(intent.data)) {
      if (!mgr.startActivity(Intent(IA_OPEN, "elfrun", intent.data))) s->hint = "无法打开运行页";
      return;
    }
    filesOpenText(s, intent.data, intent.data.substring(intent.data.lastIndexOf('/') + 1));
  }
}

static void filesDestroy(void* p) { delete (FilesState*)p; }

static void filesOpenText(FilesState* s, const String& path, const String& title) {
  s->textTitle = title;
  s->text = "";
  if (!sdReadText(path, s->text, 12000)) s->text = "（读取失败）";
  if (s->text.length() == 0) s->text = "（空文件）";
  s->mode = FM_TEXT;
  s->view.reset();
  s->needWrap = true;
}

static String uniquePath(const String& dir, const char* base, const char* ext) {
  for (int i = 0; i < 100; i++) {
    String nm = String(base) + (i > 0 ? String(i) : String("")) + ext;
    String p = joinPath(dir, nm);
    if (!sdExists(p)) return p;
  }
  return joinPath(dir, String(base) + "99" + ext);
}

static void filesOpenActions(FilesState* s, const String& name, bool isDir) {
  s->actTarget = name;
  s->actIsDir = isDir;
  s->confirmDelete = false;
  s->actSel = 0;
  s->actCount = 0;
  if (name.length() == 0) {
    s->actLabels[s->actCount++] = "新建文件";
    s->actLabels[s->actCount++] = "新建文件夹";
  } else if (isDir) {
    s->actLabels[s->actCount++] = "打开";
    s->actLabels[s->actCount++] = "重命名";
    s->actLabels[s->actCount++] = "删除";
  } else {
    s->actLabels[s->actCount++] = "打开/编辑";
    s->actLabels[s->actCount++] = "重命名";
    s->actLabels[s->actCount++] = "删除";
    s->actLabels[s->actCount++] = isMp3(name) ? "发送到音乐" : "发送意图";
  }
  s->mode = FM_ACTIONS;
}

static void filesSendIntent(FilesState* s, const String& full, const String& name) {
  if (isElf(name)) {
    if (!mgr.startActivity(Intent(IA_OPEN, "elfrun", full))) s->hint = "无法打开运行页";
  } else if (isMp3(name)) {
    // 标准 Intent：把 MP3 交给音乐 Activity 播放（H3：检查返回值）
    if (!mgr.startActivity(Intent(IA_PLAY, "music", full))) s->hint = "无法打开目标应用";
  } else {
    // 标准 Intent：启动文本编辑 Activity（files 自身处理 IA_EDIT，H3：检查返回值）
    if (!mgr.startActivity(Intent(IA_EDIT, "files", full))) s->hint = "无法打开目标应用";
  }
}

static void filesRunAction(FilesState* s, int idx) {
  String full = joinPath(s->cwd, s->actTarget);
  if (s->actTarget.length() == 0) {
    if (idx == 0) {
      String p = uniquePath(s->cwd, "新文件", ".txt");
      sdWriteText(p, "");
      filesLoadDir(s, s->cwd);
      s->editPath = p;
      s->renameMode = false;
      s->mode = FM_EDIT;
      int sl = p.lastIndexOf('/');
      String nm = p.substring(sl + 1);
      s->kb.open(nm.c_str(), "", 120, false);
    } else if (idx == 1) {
      sdMkdir(uniquePath(s->cwd, "新文件夹", ""));
      s->mode = FM_LIST;
      filesLoadDir(s, s->cwd);
    }
    return;
  }
  if (s->actIsDir) {
    if (idx == 0) { s->mode = FM_LIST; filesLoadDir(s, full); }
    else if (idx == 1) {
      s->editPath = full;
      s->renameMode = true;
      s->mode = FM_EDIT;
      s->kb.open("重命名", s->actTarget.c_str(), 39, false);
    } else if (idx == 2) {
      if (!s->confirmDelete) { s->confirmDelete = true; s->actLabels[2] = "确认删除?"; }
      else { sdRemove(full); s->mode = FM_LIST; filesLoadDir(s, s->cwd); }
    }
    return;
  }
  if (idx == 0) {
    if (isMp3(s->actTarget) || isElf(s->actTarget)) filesSendIntent(s, full, s->actTarget);
    else filesOpenText(s, full, s->actTarget);
  } else if (idx == 1) {
    s->editPath = full;
    s->renameMode = true;
    s->mode = FM_EDIT;
    s->kb.open("重命名", s->actTarget.c_str(), 39, false);
  } else if (idx == 2) {
    if (!s->confirmDelete) { s->confirmDelete = true; s->actLabels[2] = "确认删除?"; }
    else { sdRemove(full); s->mode = FM_LIST; filesLoadDir(s, s->cwd); }
  } else if (idx == 3) {
    filesSendIntent(s, full, s->actTarget);
  }
}

static void filesDraw(void* p, Canvas& c) {
  FilesState* s = (FilesState*)p;
  c.fillScreen(0);

  if (s->mode == FM_EDIT) { s->kb.draw(c); return; }
  if (s->mode == FM_ACTIONS) {
    String tt = s->actTarget.length() ? s->actTarget : String("当前目录");
    uiPageHeader(c, (String("操作: ") + tt).c_str());
    const char* ptrs[6];
    for (int i = 0; i < s->actCount; i++) ptrs[i] = s->actLabels[i].c_str();
    uiActionList(c, ptrs, s->actCount, s->actSel, ACT_Y0, ACT_RH);
    if (s->hint.length()) uiFooterHint(c, s->hint.c_str());
    return;
  }
  if (s->mode == FM_TEXT) {
    uiPageHeader(c, s->textTitle.c_str());
    if (s->needWrap) {
      s->view.wrap(c, s->text, 180, TF_BODY);
      s->needWrap = false;
    }
    s->view.draw(c, 8, 33, 192, 160, 20, TF_BODY);
    uiFooterHint(c, s->hint.length() ? s->hint.c_str() : "长按操作");
    return;
  }

  // 列表模式
  String path = s->cwd;
  if (path.length() == 0) path = "/";
  String title = fileSelecting(s)
      ? String(s->pickMode == 1 ? "选择密钥 " : (s->pickMode == 2 ? "选择推送文件 " : "选择文件 ")) + path
      : String("文件 ") + path;
  uiPageHeader(c, title.c_str());

  if (!sdReady()) {
    txtCenter(c, SCR_W / 2, 96, "SD 卡未挂载", TF_MID);
    return;
  }

  int rowOff = 0;
  if (fileSelecting(s)) {
    txtDraw(c, 28, FL_Y0 + 17,
            s->pickMode == 1 ? "不使用密钥（密码登录）" : "取消选择", TF_BODY);
    c.drawLine(8, FL_Y0 + FL_RH - 2, 192, FL_Y0 + FL_RH - 2, 1);
    rowOff = 1;
  }

  if (s->n == 0 && !fileSelecting(s)) {
    String nt = s->notice.length() ? s->notice : String("（空目录）");
    txtCenter(c, SCR_W / 2, 96, nt.c_str(), TF_BODY);
  } else {
    int vis = FL_ROWS - rowOff;
    for (int i = 0; i < vis; i++) {
      int idx = s->first + i;
      if (idx >= s->n) break;
      const SdEntry& en = s->entries[idx];
      int y = FL_Y0 + (i + rowOff) * FL_RH;
      uiIconScaled(c, en.isDir ? IC_FOLDER : IC_FILE, 8, y + 5, 14);
      String name = en.name;
      if (en.isDir && name != "..") name += "/";
      int16_t reserve = en.isDir ? 6 : 34;
      String shown = txtEllipsize(c, name, 192 - 28 - reserve, TF_BODY);
      txtDraw(c, 28, y + 17, shown.c_str(), TF_BODY);
      if (!en.isDir) {
        char sz[12];
        formatSize(en.size, sz, sizeof(sz));
        txtRight(c, 194, y + 16, sz, TF_SMALL);
      }
      c.drawLine(8, y + FL_RH - 2, 192, y + FL_RH - 2, 1);
    }
    uiScrollBar(c, FL_Y0 + rowOff * FL_RH, vis * FL_RH, s->n, vis, s->first);
  }
  if (s->hint.length()) uiFooterHint(c, s->hint.c_str());
  else if (!fileSelecting(s)) uiFooterHint(c, "长按操作");
}

static bool filesTapList(FilesState* s, int16_t x, int16_t y) {
  if (!sdReady()) { s->notice = ""; return true; }
  if (y < FL_Y0 || y >= FL_Y0 + FL_ROWS * FL_RH) return false;
  int row = (y - FL_Y0) / FL_RH;
  if (fileSelecting(s)) {
    if (row == 0) {
      // 取消选择：统一回传 ok=false
      mgr.finish(IntentResult(0, false));
      return true;
    }
    row -= 1;
  }
  int idx = s->first + row;
  if (idx < 0 || idx >= s->n) return false;
  SdEntry en = s->entries[idx];
  if (en.isDir) {
    filesLoadDir(s, en.name == ".." ? parentOf(s->cwd) : joinPath(s->cwd, en.name));
    return true;
  }
  String full = joinPath(s->cwd, en.name);
  if (fileSelecting(s)) {
    mgr.finish(IntentResult(0, true, full));
    return true;
  }
  filesSendIntent(s, full, en.name);
  return true;
}

static bool filesEvent(void* p, const Event& e) {
  FilesState* s = (FilesState*)p;
  s->hint = "";  // 任意交互后清除瞬时提示
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String v = String(s->kb.text());
      v.trim();
      s->kb.close();
      if (s->renameMode) {
        if (v.length() && v != ".." && v.indexOf('/') < 0) {
          sdRename(s->editPath, joinPath(s->cwd, v));
          s->notice = "已重命名";
        }
      } else {
        sdWriteText(s->editPath, v);
        s->notice = "已保存";
      }
      s->mode = FM_LIST;
      filesLoadDir(s, s->cwd);
      return true;
    }
    if (r < 0) { s->kb.close(); s->mode = FM_LIST; filesLoadDir(s, s->cwd); return true; }
    return r != 0;
  }
  // SD 未挂载：点按 / BOOT 重新尝试挂载
  if (!sdReady()) {
    if (e.type == Event::TAP || e.type == Event::KEY) {
      sdRemount();
      filesLoadDir(s, s->cwd);
      return true;
    }
    return false;
  }
  if (s->mode == FM_ACTIONS) {
    if (e.type == Event::BACK) { s->mode = FM_LIST; return true; }
    if (e.type == Event::TAP) {
      if (e.y >= ACT_Y0 && e.y < ACT_Y0 + s->actCount * ACT_RH) {
        int idx = (e.y - ACT_Y0) / ACT_RH;
        s->actSel = idx;
        filesRunAction(s, idx);
        return true;
      }
      s->mode = FM_LIST;
      return true;
    }
    if (e.type == Event::KEY)  { s->actSel = (s->actSel + s->actCount - 1) % s->actCount; return true; }
    if (e.type == Event::KEY2) { s->actSel = (s->actSel + 1) % s->actCount; return true; }
    return false;
  }
  if (s->mode == FM_TEXT) {
    if (e.type == Event::BACK) { s->mode = FM_LIST; return true; }
    if (e.type == Event::LONG_TAP) { filesOpenActions(s, s->textTitle, false); return true; }
    if (e.type == Event::SWIPE) { s->view.scrollBy(e.dy < 0 ? 3 : -3); return true; }
    if (e.type == Event::KEY)  { s->view.scrollBy(-5); return true; }
    if (e.type == Event::KEY2) { s->view.scrollBy(5);  return true; }
    if (e.type == Event::TAP)  { s->view.scrollBy(e.y > 110 ? 4 : -4); return true; }
    return false;
  }
  int vis = FL_ROWS - (fileSelecting(s) ? 1 : 0);
  int maxFirst = s->n > vis ? s->n - vis : 0;
  if (e.type == Event::BACK) {
    if (fileSelecting(s)) {
      mgr.finish(IntentResult(0, false));
      return true;
    }
    if (s->cwd != SD_ROOT) {
      filesLoadDir(s, parentOf(s->cwd));
      return true;
    }
    return false;
  }
  // 长按唤出操作列表（空白长按=新建菜单）
  if (e.type == Event::LONG_TAP && !fileSelecting(s)) {
    int rowOff = 0;
    if (e.y >= FL_Y0 && e.y < FL_Y0 + FL_ROWS * FL_RH) {
      int row = (e.y - FL_Y0) / FL_RH;
      int idx = s->first + row - rowOff;
      if (idx >= 0 && idx < s->n) {
        SdEntry en = s->entries[idx];
        filesOpenActions(s, en.name, en.isDir);
        return true;
      }
    }
    filesOpenActions(s, "", false);
    return true;
  }
  if (e.type == Event::SWIPE) {
    int step = e.dy < 0 ? 3 : -3;
    s->first = constrain(s->first + step, 0, maxFirst);
    return true;
  }
  if (e.type == Event::KEY || e.type == Event::KEY2) {
    int dir = (e.type == Event::KEY) ? -1 : 1;
    s->first = constrain(s->first + dir * 3, 0, maxFirst);
    return true;
  }
  if (e.type == Event::TAP) return filesTapList(s, e.x, e.y);
  return false;
}

const App filesApp = {
  "files", filesCreate, filesDestroy, nullptr, nullptr,
  filesDraw, filesEvent, 0, filesOnIntent, nullptr
};

// ================================ Reader ================================
struct ReaderState {
  ScrollView view;
  String text;
  bool wrapped = false;
};

static const char* kReaderFallback =
    "欢迎使用墨水电纸阅读器！\n\n"
    "把想要阅读的文本放到 SD 卡的 /readme.txt（FAT32 格式），重新打开本应用即可显示。\n\n"
"· BOOT 单击：向上翻页\n"
    "· PWR 短按：向下翻页\n"
    "SD 卡文件说明：\n"
    "· /totp.txt：身份验证器令牌，每行一个\n"
    "  示例：GitHub:JBSWY3DPEHPK3PXP\n"
    "  或 otpauth://totp/... 链接\n"
    "· /notes.txt：笔记应用保存的文件\n"
    "· *.mp3：音乐应用中可播放\n\n"
    "网络与时间：\n"
    "在 WiFi 应用中扫描并连接网络（支持中文热点名称），联网后自动 NTP 对时并写入 RTC，断电也能保留时间。\n\n"
    "天气：\n"
    "天气应用通过 Open-Meteo 获取实时天气与三天预报，点击城市名称可用中文输入法修改城市。\n\n"
    "音乐：\n"
    "音乐应用支持播放 SD 卡中的 MP3，也可在线搜索网易云音乐并流式播放。\n\n"
    "关机：\n"
    "长按 PWR 约 1.5 秒关机；电池供电时会释放电源锁存，彻底断电。\n";

static void* readerCreate() {
  ReaderState* s = new ReaderState();
  String t;
  if (sdReady() && sdReadText(actPath("readme.txt"), t, 12000) && t.length() > 0) {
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
  if (!s->wrapped) {
    s->view.wrap(c, s->text, 180, TF_BODY);
    s->wrapped = true;
  }
  s->view.draw(c, 8, 22, 192, 176, 20, TF_BODY);
}

static bool readerEvent(void* p, const Event& e) {
  ReaderState* s = (ReaderState*)p;
  if (e.type == Event::SWIPE) {
    s->view.scrollBy(e.dy < 0 ? 3 : -3);
    return true;
  }
  if (e.type == Event::TAP) {
    s->view.scrollBy(e.y > 100 ? 5 : -5);
    return true;
  }
  if (e.type == Event::KEY)  { s->view.scrollBy(-5); return true; }   // BOOT 向上
  if (e.type == Event::KEY2) { s->view.scrollBy(5);  return true; }   // PWR 向下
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
  if (sdReady() && sdReadText(actPath("notes.txt"), t, 4000)) {
    s->text = t;
  } else if (s_notesFallback.length()) {
    s->text = s_notesFallback;
  } else {
    s->text = "点按屏幕开始编辑，支持中文拼音输入。\n内容保存在 SD 卡 /notes.txt";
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
  if (!s->wrapped) {
    s->view.wrap(c, s->text, 180, TF_BODY);
    s->wrapped = true;
  }
  s->view.draw(c, 8, 22, 192, 176, 20, TF_BODY);
}

static bool notesEvent(void* p, const Event& e) {
  NotesState* s = (NotesState*)p;
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      s->text = String(s->kb.text());
      s->kb.close();
      s->wrapped = false;
      if (s->text.length() == 0) s->text = " ";
      bool ok = sdReady() && sdWriteText(actPath("notes.txt"), s->text);
      if (!ok) s_notesFallback = s->text;
      return true;
    }
    if (r < 0) { s->kb.close(); return true; }
    return r != 0;
  }
  if (e.type == Event::BACK) return false;
  if (e.type == Event::SWIPE) {
    s->view.scrollBy(e.dy < 0 ? 3 : -3);
    return true;
  }
  if (e.type == Event::KEY)  { s->view.scrollBy(-4); return true; }   // BOOT 向上
  if (e.type == Event::KEY2) { s->view.scrollBy(4);  return true; }   // PWR 向下
  if (e.type == Event::TAP) {
    String one = s->text;
    one.replace("\n", " ");
    s->kb.open("编辑笔记", one.c_str(), 120, false);
    return true;
  }
  return false;
}

const App notesApp = {
  "notes", notesCreate, notesDestroy, nullptr, nullptr,
  notesDraw, notesEvent, 0
};
