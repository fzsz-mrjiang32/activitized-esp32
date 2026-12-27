#include "apps.h"
#include "ui.h"
#include "config.h"
#include "net.h"
#include "online.h"
#include "keyboard.h"
#include "httpcache.h"
#include "imap.h"
#include "component.h"
#include <Preferences.h>
#include <WiFi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ============================== 公共 ==============================
static const int TB_X1 = 4, TB_X2 = 68, TB_Y = 18, TB_W = 60, TB_H = 24;
COMPONENT_ASSERT_TOUCHABLE(TB_W, TB_H);

static bool freshSince(uint32_t sinceMs, uint32_t ttlMs) {
  uint32_t now = millis();
  return now >= sinceMs && (now - sinceMs) < ttlMs;
}

static void drawTopButtons(Canvas& c, Button* b1, Button* b2) {
  if (b1) b1->draw(c, false);
  if (b2) b2->draw(c, false);
}

// ============================== GitHub 动态 ==============================
// 公共事件 API（HTTPS + 全局缓存 5 分钟）：
//   https://api.github.com/users/<user>/events/public?per_page=12
// 需要 User-Agent；无 Token 时匿名限流 60 次/小时，缓存可显著减少请求。
enum GhPhase : uint8_t { GH_LOAD, GH_IDLE, GH_ERR };

struct GhItem {
  String type;
  String repo;
  String when;
};

struct GithubState {
  String user;
  String err;
  GhPhase phase = GH_LOAD;
  bool force = false;
  GhItem items[12];
  int n = 0;
  int first = 0;
  SoftKeyboard kb;
  Button* btnRefresh = nullptr;
  Button* btnUser = nullptr;
};

static const int GH_Y0 = 50, GH_RH = 22, GH_ROWS = 6;

static void ghStartLoad(GithubState* s, bool force) {
  s->force = force;
  s->err = "";
  s->phase = GH_LOAD;
  s->first = 0;
}

static const char* ghTypeCn(const String& t) {
  if (t == "PushEvent") return "推送";
  if (t == "IssuesEvent") return "议题";
  if (t == "IssueCommentEvent") return "评论";
  if (t == "PullRequestEvent") return "PR";
  if (t == "PullRequestReviewEvent") return "评审";
  if (t == "WatchEvent") return "标星";
  if (t == "ForkEvent") return "派生";
  if (t == "CreateEvent") return "创建";
  if (t == "DeleteEvent") return "删除";
  if (t == "ReleaseEvent") return "发布";
  if (t == "PublicEvent") return "公开";
  if (t == "MemberEvent") return "成员";
  return "动态";
}

static int ghParseEvents(const String& body, GhItem* out, int max) {
  int n = 0;
  int pos = 0;
  while (n < max) {
    int ti = body.indexOf("\"type\"", pos);
    if (ti < 0) break;
    int tc = body.indexOf(':', ti + 6);
    if (tc < 0) break;
    int q1 = body.indexOf('"', tc + 1);
    int q2 = (q1 >= 0) ? body.indexOf('"', q1 + 1) : -1;
    if (q1 < 0 || q2 < 0) break;
    String type = body.substring(q1 + 1, q2);

    String repo = "";
    int ri = body.indexOf("\"repo\"", q2);
    if (ri >= 0 && ri - q2 < 600) {
      int rn = body.indexOf("\"name\"", ri);
      if (rn >= 0 && rn - ri < 400) {
        int rc = body.indexOf(':', rn + 6);
        if (rc > 0) {
          int a = body.indexOf('"', rc + 1);
          int b = (a >= 0) ? body.indexOf('"', a + 1) : -1;
          if (b > a) repo = body.substring(a + 1, b);
        }
      }
    }

    String when = "";
    int ci = body.indexOf("\"created_at\"", q2);
    if (ci >= 0 && ci - q2 < 900) {
      int cc = body.indexOf(':', ci + 12);
      if (cc > 0) {
        int a = body.indexOf('"', cc + 1);
        int b = (a >= 0) ? body.indexOf('"', a + 1) : -1;
        if (b > a) {
          when = body.substring(a + 1, b);
          if (when.length() >= 16) when = when.substring(11, 16);
        }
      }
    }

    out[n].type = ghTypeCn(type);
    out[n].repo = repo;
    out[n].when = when;
    n++;
    pos = q2 + 1;
  }
  return n;
}

static void ghFetch(GithubState* s) {
  if (!netConnected()) {
    s->err = "未连接 WiFi";
    s->phase = GH_ERR;
    return;
  }
  String url = String("https://api.github.com/users/") + urlEncode(s->user) +
               "/events/public?per_page=12";
  String headers = "User-Agent: Activitized-ePaper\nAccept: application/vnd.github+json\n";
  String body;
  int code = 0;
  bool ok = httpGetCached(url, headers, 300UL * 1000UL, body, s->force, &code);
  bool forced = s->force;
  s->force = false;
  if (!ok) {
    if (code == 404) {
      s->err = String("用户不存在: ") + s->user;
    } else if (code == 403 && !forced) {
      s->err = "API 限流（匿名 60 次/时）";
    } else if (code == 403) {
      s->err = "请求被限流，请稍后再试";
    } else if (code == 0) {
      s->err = "HTTPS 连接失败";
    } else {
      char eb[32];
      snprintf(eb, sizeof(eb), "请求失败 HTTP %d", code);
      s->err = eb;
    }
    Serial.printf("[github] fetch failed http=%d\n", code);
    s->phase = GH_ERR;
    return;
  }
  s->n = ghParseEvents(body, s->items, 12);
  s->first = 0;
  s->err = "";
  s->phase = GH_IDLE;
  Serial.printf("[github] %s -> %d events\n", s->user.c_str(), s->n);
}

static void* ghCreate() {
  GithubState* s = new GithubState();
  Preferences p;
  p.begin("github", true);
  s->user = p.getString("user", "torvalds");
  p.end();
  if (s->user.length() == 0) s->user = "torvalds";
  s->btnRefresh = new Button(CBox(TB_X1, TB_Y, TB_W, TB_H), "刷新",
                             [s]() { ghStartLoad(s, true); }, 0, false, TF_SMALL,
                             Button::ALIGN_CENTER);
  s->btnUser = new Button(CBox(TB_X2, TB_Y, TB_W, TB_H), "用户",
                          [s]() { s->kb.open("GitHub 用户名", s->user.c_str(), 39, false); }, 1,
                          false, TF_SMALL, Button::ALIGN_CENTER);
  s->phase = GH_LOAD;
  return s;
}

static void ghDestroy(void* p) {
  GithubState* s = (GithubState*)p;
  delete s->btnRefresh;
  delete s->btnUser;
  delete s;
}

static void ghDraw(void* p, Canvas& c) {
  GithubState* s = (GithubState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) {
    s->kb.draw(c);
    return;
  }
  drawTopButtons(c, s->btnRefresh, s->btnUser);
  String at = String("@") + s->user;
  at = txtEllipsize(c, at, 66, TF_SMALL);
  txtRight(c, 196, 34, at.c_str(), TF_SMALL);

  if (s->phase == GH_LOAD) {
    txtCenter(c, SCR_W / 2, 92, "正在获取 GitHub 动态...", TF_BODY);
    txtCenter(c, SCR_W / 2, 116, "HTTPS + 缓存(5分钟)", TF_SMALL);
    return;
  }
  if (s->phase == GH_ERR) {
    txtCenter(c, SCR_W / 2, 86, "获取失败", TF_MID);
    String em = txtEllipsize(c, s->err, 182, TF_BODY);
    txtCenter(c, SCR_W / 2, 112, em.c_str(), TF_BODY);
    txtCenter(c, SCR_W / 2, 142, "点按任意处重试", TF_SMALL);
    return;
  }
  if (s->n == 0) {
    txtCenter(c, SCR_W / 2, 100, "暂无公开动态", TF_BODY);
  } else {
    for (int i = 0; i < GH_ROWS; i++) {
      int idx = s->first + i;
      if (idx >= s->n) break;
      int y = GH_Y0 + i * GH_RH;
      const GhItem& it = s->items[idx];
      c.drawRoundRect(4, y, 36, 18, 4, 1);
      txtCenter(c, 22, y + 13, it.type.c_str(), TF_SMALL);
      String r = txtEllipsize(c, it.repo, 118, TF_SMALL);
      txtDraw(c, 44, y + 13, r.c_str(), TF_SMALL);
      txtRight(c, 196, y + 13, it.when.c_str(), TF_SMALL);
    }
    if (s->n > GH_ROWS) {
      int barX = 197, barY = GH_Y0, barH = GH_ROWS * GH_RH - 4;
      c.drawRect(barX, barY, 3, barH, 1);
      int thumb = barH * GH_ROWS / s->n;
      if (thumb < 8) thumb = 8;
      int maxFirst = s->n - GH_ROWS;
      int ty = barY + (barH - thumb) * s->first / (maxFirst > 0 ? maxFirst : 1);
      c.fillRect(barX, ty, 3, thumb, 1);
    }
  }
  txtCenter(c, SCR_W / 2, 197, "BOOT上 PWR下 滑动 2xPWR刷新", TF_SMALL);
}

static bool ghEvent(void* p, const Event& e) {
  GithubState* s = (GithubState*)p;
  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String v = String(s->kb.text());
      v.trim();
      s->kb.close();
      if (v.length()) {
        if (v.startsWith("@")) v.remove(0, 1);
        if (v.length()) {
          s->user = v;
          Preferences pr;
          pr.begin("github", false);
          pr.putString("user", s->user);
          pr.end();
          ghStartLoad(s, true);
        }
      }
      return true;
    }
    if (r < 0) {
      s->kb.close();
      return true;
    }
    return r != 0;
  }
  if (e.type == Event::TICK) {
    if (s->phase == GH_LOAD) {
      ghFetch(s);
      return true;
    }
    return false;
  }
  if (e.type == Event::TAP) {
    if (s->btnRefresh->box().contains(e.x, e.y)) return s->btnRefresh->activate();
    if (s->btnUser->box().contains(e.x, e.y)) return s->btnUser->activate();
    if (s->phase == GH_ERR) {
      ghStartLoad(s, true);
      return true;
    }
    return false;
  }
  if (e.type == Event::CONFIRM) {
    ghStartLoad(s, true);
    return true;
  }
  if (s->phase != GH_IDLE) return false;
  int maxFirst = s->n - GH_ROWS;
  if (maxFirst < 0) maxFirst = 0;
  if (e.type == Event::KEY) {            // BOOT 向上
    if (s->first > 0) { s->first--; return true; }
    return false;
  }
  if (e.type == Event::KEY2) {           // PWR 向下
    if (s->first < maxFirst) { s->first++; return true; }
    return false;
  }
  if (e.type == Event::SWIPE) {
    int step = e.dy < 0 ? 2 : -2;
    int nf = s->first + step;
    if (nf < 0) nf = 0;
    if (nf > maxFirst) nf = maxFirst;
    if (nf != s->first) { s->first = nf; return true; }
    return false;
  }
  return false;
}

const App githubApp = {
  "github", ghCreate, ghDestroy, nullptr, nullptr,
  ghDraw, ghEvent, 50
};

// ============================== 邮件（IMAP over TLS） ==============================
// 账号保存在 NVS "mail"（host/port/user/pass，pass 为邮箱授权码）。
// 内存缓存：邮件头 10 分钟、正文 30 分钟，重复进入/查看不重复登录收信。
enum MailPhase : uint8_t { ML_LIST, ML_LOAD, ML_ERR, ML_BODY_LOAD, ML_BODY, ML_CFG };

static const int ML_Y0 = 50, ML_RH = 34, ML_ROWS = 4;
static const int CFG_X = 5, CFG_Y0 = 20, CFG_W = 190, CFG_H = 28, CFG_ROW_H = 32;
COMPONENT_ASSERT_TOUCHABLE(CFG_W, CFG_H);

struct MailState {
  MailPhase phase = ML_LIST;
  MailConfig cfg;
  MailHeader hdr[16];
  int n = 0;
  int total = 0;
  int sel = 0;
  int first = 0;
  String err;
  bool bodyErr = false;
  bool forceHeaders = false;
  String body;
  String bodySubj;
  ScrollView view;
  bool wrapped = false;
  SoftKeyboard kb;
  int editField = 0;
  Button* btnRefresh = nullptr;
  Button* btnCfg = nullptr;
  ComponentPanel cfgPanel;
  Button* cfgBtns[5] = {nullptr};
};

// 跨界面实例保留的缓存
static MailHeader s_hdrCache[16];
static int s_hdrCount = 0;
static int s_hdrTotal = 0;
static uint32_t s_hdrMs = 0;
static bool s_hdrValid = false;
static int s_bodySeq = -1;
static String s_bodyText;
static uint32_t s_bodyMs = 0;

static void mailStartLoad(MailState* s, bool force);
static void mailCfgActivate(MailState* s, int idx);
static void mailOpenSelected(MailState* s);

static void mailSyncCfg(MailState* s) {
  if (!s->cfgBtns[0]) return;
  s->cfgBtns[0]->setLabel(String("服务器  ") + s->cfg.host);
  s->cfgBtns[1]->setLabel(String("端口  ") + String((unsigned)s->cfg.port));
  s->cfgBtns[2]->setLabel(String("账号  ") + (s->cfg.user.length() ? s->cfg.user : String("(未设置)")));
  s->cfgBtns[3]->setLabel(String("授权码  ") + (s->cfg.pass.length() ? String("******") : String("(未设置)")));
  s->cfgBtns[4]->setLabel("保存并刷新邮件");
}

static void* mailCreate() {
  MailState* s = new MailState();
  mailLoadConfig(s->cfg);
  if (s->cfg.port == 0) s->cfg.port = 993;

  s->btnRefresh = new Button(CBox(TB_X1, TB_Y, TB_W, TB_H), "刷新",
                             [s]() { mailStartLoad(s, true); }, 0, false, TF_SMALL,
                             Button::ALIGN_CENTER);
  s->btnCfg = new Button(CBox(TB_X2, TB_Y, TB_W, TB_H), "配置",
                         [s]() {
                           s->phase = ML_CFG;
                           mailSyncCfg(s);
                           s->cfgPanel.focus(0);
                         },
                         1, false, TF_SMALL, Button::ALIGN_CENTER);

  for (int i = 0; i < 5; i++) {
    CBox b(CFG_X, CFG_Y0 + i * CFG_ROW_H, CFG_W, CFG_H);
    s->cfgBtns[i] = new Button(b, "", [s, i]() { mailCfgActivate(s, i); },
                               (uint8_t)i, false, TF_SMALL, Button::ALIGN_LEFT);
    s->cfgPanel.add(s->cfgBtns[i]);
  }
  mailSyncCfg(s);

  if (s_hdrValid && freshSince(s_hdrMs, 10UL * 60UL * 1000UL)) {
    s->n = s_hdrCount;
    s->total = s_hdrTotal;
    for (int i = 0; i < s->n; i++) s->hdr[i] = s_hdrCache[i];
    s->phase = ML_LIST;
  } else {
    s->phase = ML_LOAD;
  }
  return s;
}

static void mailDestroy(void* p) {
  MailState* s = (MailState*)p;
  delete s->btnRefresh;
  delete s->btnCfg;
  for (int i = 0; i < 5; i++) delete s->cfgBtns[i];
  delete s;
}

static void mailInvalidateCache() {
  s_hdrValid = false;
  s_hdrCount = 0;
  s_bodySeq = -1;
  s_bodyText = "";
  s_bodyMs = 0;
}

static void mailStartLoad(MailState* s, bool force) {
  s->forceHeaders = force;
  s->err = "";
  s->bodyErr = false;
  s->phase = ML_LOAD;
}

static String mailShortDate(const String& d) {
  // 例: Wed, 24 Dec 2026 12:34:56 +0800 -> 12-24 12:34
  int c = d.indexOf(',');
  String t = (c >= 0) ? d.substring(c + 1) : d;
  t.trim();
  int sp1 = t.indexOf(' ');
  if (sp1 <= 0) return d.length() > 12 ? d.substring(0, 12) : d;
  String day = t.substring(0, sp1);
  int m1 = sp1 + 1;
  int sp2 = t.indexOf(' ', m1);
  if (sp2 <= m1) return d.length() > 12 ? d.substring(0, 12) : d;
  String mon = t.substring(m1, sp2);
  int sp3 = t.indexOf(' ', sp2 + 1);
  if (sp3 < 0) return d.length() > 12 ? d.substring(0, 12) : d;
  int sp4 = t.indexOf(' ', sp3 + 1);
  String tm = (sp4 > 0) ? t.substring(sp3 + 1, sp4) : t.substring(sp3 + 1);
  if (tm.length() > 5) tm = tm.substring(0, 5);
  static const char* mons[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  int mn = 0;
  for (int i = 0; i < 12; i++) {
    if (mon.startsWith(mons[i])) { mn = i + 1; break; }
  }
  if (mn == 0) return d.length() > 12 ? d.substring(0, 12) : d;
  char b[24];
  snprintf(b, sizeof(b), "%02d-%02d %s", mn, day.toInt(), tm.c_str());
  return String(b);
}

static void mailEnsureVisible(MailState* s) {
  if (s->n <= 0) {
    s->sel = 0;
    s->first = 0;
    return;
  }
  if (s->sel < 0) s->sel = 0;
  if (s->sel >= s->n) s->sel = s->n - 1;
  if (s->sel < s->first) s->first = s->sel;
  if (s->sel >= s->first + ML_ROWS) s->first = s->sel - ML_ROWS + 1;
  int maxFirst = s->n - ML_ROWS;
  if (maxFirst < 0) maxFirst = 0;
  if (s->first > maxFirst) s->first = maxFirst;
  if (s->first < 0) s->first = 0;
}

static void mailDoLoad(MailState* s) {
  s->bodyErr = false;
  if (!netConnected()) {
    s->err = "未连接 WiFi";
    s->phase = ML_ERR;
    return;
  }
  if (s->cfg.user.length() == 0) {
    s->err = "请先点配置填写邮箱账号";
    s->phase = ML_ERR;
    return;
  }
  bool cacheOk = !s->forceHeaders && s_hdrValid && s_hdrCount >= 0 &&
                 freshSince(s_hdrMs, 10UL * 60UL * 1000UL);
  if (!cacheOk) {
    MailHeader tmp[16];
    int count = 0, total = 0;
    String err;
    bool ok = mailFetchHeaders(s->cfg, tmp, 16, count, total, err);
    s->forceHeaders = false;
    if (!ok) {
      s->err = err.length() ? err : "收件箱读取失败";
      Serial.printf("[mail] fetch headers failed: %s\n", s->err.c_str());
      s->phase = ML_ERR;
      return;
    }
    if (count > 16) count = 16;
    for (int i = 0; i < count; i++) s_hdrCache[i] = tmp[i];
    s_hdrCount = count;
    s_hdrTotal = total;
    s_hdrMs = millis();
    s_hdrValid = true;
    s_bodySeq = -1;
    s_bodyText = "";
    Serial.printf("[mail] headers: %d/%d\n", count, total);
  }
  s->n = s_hdrCount;
  s->total = s_hdrTotal;
  for (int i = 0; i < s->n; i++) s->hdr[i] = s_hdrCache[i];
  mailEnsureVisible(s);
  s->phase = ML_LIST;
}

static void mailOpenSelected(MailState* s) {
  if (s->sel < 0 || s->sel >= s->n) return;
  s->bodySubj = s->hdr[s->sel].subject.length() ? s->hdr[s->sel].subject : String("(无主题)");
  s->err = "";
  s->bodyErr = false;
  s->phase = ML_BODY_LOAD;
}

static void mailDoBody(MailState* s) {
  if (s->sel < 0 || s->sel >= s->n) {
    s->phase = ML_LIST;
    return;
  }
  int seq = s->hdr[s->sel].seq;
  if (s_bodySeq == seq && s_bodyText.length() &&
      freshSince(s_bodyMs, 30UL * 60UL * 1000UL)) {
    s->body = s_bodyText;
    s->wrapped = false;
    s->view.reset();
    s->phase = ML_BODY;
    return;
  }
  if (!netConnected()) {
    s->err = "未连接 WiFi";
    s->bodyErr = true;
    s->phase = ML_ERR;
    return;
  }
  String body, err;
  bool ok = mailFetchBody(s->cfg, seq, body, err);
  if (!ok) {
    s->err = err.length() ? err : "正文读取失败";
    s->bodyErr = true;
    s->phase = ML_ERR;
    Serial.printf("[mail] fetch body seq=%d failed: %s\n", seq, s->err.c_str());
    return;
  }
  s->body = body;
  s->wrapped = false;
  s->view.reset();
  s_bodySeq = seq;
  s_bodyText = body;
  s_bodyMs = millis();
  s->phase = ML_BODY;
}

static void mailApplyField(MailState* s, int field, String v) {
  v.trim();
  switch (field) {
    case 0: {
      v.replace("imaps://", "");
      v.replace("imap://", "");
      while (v.endsWith("/")) v.remove(v.length() - 1);
      if (v.length()) s->cfg.host = v;
      break;
    }
    case 1: {
      long p = v.toInt();
      s->cfg.port = (p >= 1 && p <= 65535) ? (uint16_t)p : 993;
      break;
    }
    case 2:
      s->cfg.user = v;
      break;
    case 3:
      s->cfg.pass = v;
      break;
  }
  if (s->cfg.port == 0) s->cfg.port = 993;
  mailSaveConfig(s->cfg);
  mailInvalidateCache();
  mailSyncCfg(s);
}

static void mailCfgActivate(MailState* s, int idx) {
  if (idx < 0 || idx >= 5) return;
  if (idx == 4) {
    if (s->cfg.port == 0) s->cfg.port = 993;
    mailSaveConfig(s->cfg);
    mailInvalidateCache();
    mailStartLoad(s, true);
    return;
  }
  s->editField = idx;
  const char* title = "IMAP 服务器";
  String init = s->cfg.host;
  uint8_t maxLen = 48;
  bool masked = false;
  switch (idx) {
    case 0: title = "IMAP 服务器"; init = s->cfg.host; maxLen = 48; break;
    case 1: title = "IMAP 端口"; init = String((unsigned)s->cfg.port); maxLen = 5; break;
    case 2: title = "邮箱账号"; init = s->cfg.user; maxLen = 48; break;
    case 3: title = "授权码"; init = s->cfg.pass; maxLen = 48; masked = true; break;
  }
  s->kb.open(title, init.c_str(), maxLen, masked);
}

static void mailDrawTopBar(MailState* s, Canvas& c) {
  drawTopButtons(c, s->btnRefresh, s->btnCfg);
  String info = s->total > 0 ? (String(s->total) + "封") : String("IMAP");
  info = txtEllipsize(c, info, 62, TF_SMALL);
  txtRight(c, 196, 34, info.c_str(), TF_SMALL);
}

static void mailDrawRows(MailState* s, Canvas& c) {
  if (s->n == 0) {
    txtCenter(c, SCR_W / 2, 96, "收件箱为空", TF_BODY);
    txtCenter(c, SCR_W / 2, 120, "点按刷新重新收取", TF_SMALL);
    return;
  }
  for (int i = 0; i < ML_ROWS; i++) {
    int idx = s->first + i;
    if (idx >= s->n) break;
    int y = ML_Y0 + i * ML_RH;
    const MailHeader& h = s->hdr[idx];
    if (idx == s->sel) {
      c.drawRoundRect(4, y, 192, ML_RH - 2, 5, 1);
      c.drawRoundRect(5, y + 1, 190, ML_RH - 4, 4, 1);
    }
    String from = h.from.length() ? h.from : String("(未知发件人)");
    from = txtEllipsize(c, from, 104, TF_SMALL);
    txtDraw(c, 10, y + 13, from.c_str(), TF_SMALL);
    String dt = mailShortDate(h.date);
    txtRight(c, 192, y + 13, dt.c_str(), TF_SMALL);
    String subj = h.subject.length() ? h.subject : String("(无主题)");
    subj = txtEllipsize(c, subj, 176, TF_SMALL);
    txtDraw(c, 10, y + 27, subj.c_str(), TF_SMALL);
  }
  if (s->n > ML_ROWS) {
    int barX = 197, barY = ML_Y0, barH = ML_ROWS * ML_RH - 6;
    c.drawRect(barX, barY, 3, barH, 1);
    int thumb = barH * ML_ROWS / s->n;
    if (thumb < 8) thumb = 8;
    int maxFirst = s->n - ML_ROWS;
    int ty = barY + (barH - thumb) * s->first / (maxFirst > 0 ? maxFirst : 1);
    c.fillRect(barX, ty, 3, thumb, 1);
  }
}

static void mailDrawBody(MailState* s, Canvas& c) {
  String t = txtEllipsize(c, s->bodySubj, 184, TF_SMALL);
  txtDraw(c, 8, 28, t.c_str(), TF_SMALL);
  c.drawLine(4, 33, 196, 33, 1);
  if (!s->wrapped) {
    s->view.wrap(c, s->body.length() ? s->body : String("(无正文)"), 178, TF_SMALL);
    s->wrapped = true;
  }
  s->view.draw(c, 8, 37, 182, 140, 15, TF_SMALL);
  txtCenter(c, SCR_W / 2, 194, "BOOT上 PWR下 滑动 2xBOOT返回", TF_SMALL);
}

static void mailDraw(void* p, Canvas& c) {
  MailState* s = (MailState*)p;
  c.fillScreen(0);
  if (s->kb.isOpen()) {
    s->kb.draw(c);
    return;
  }
  if (s->phase == ML_CFG) {
    mailSyncCfg(s);
    s->cfgPanel.draw(c);
    txtCenter(c, SCR_W / 2, 195, "BOOT上 PWR下 双击编辑 2xBOOT返回", TF_SMALL);
    return;
  }
  if (s->phase == ML_BODY) {
    mailDrawBody(s, c);
    return;
  }
  if (s->phase == ML_BODY_LOAD) {
    String t = txtEllipsize(c, s->bodySubj, 184, TF_SMALL);
    txtDraw(c, 8, 28, t.c_str(), TF_SMALL);
    c.drawLine(4, 33, 196, 33, 1);
    txtCenter(c, SCR_W / 2, 100, "正在读取正文...", TF_BODY);
    txtCenter(c, SCR_W / 2, 124, "IMAP over TLS", TF_SMALL);
    return;
  }

  mailDrawTopBar(s, c);
  if (s->phase == ML_LOAD) {
    txtCenter(c, SCR_W / 2, 92, "正在收取邮件...", TF_BODY);
    txtCenter(c, SCR_W / 2, 116, "IMAP over TLS 993", TF_SMALL);
    return;
  }
  if (s->phase == ML_ERR) {
    txtCenter(c, SCR_W / 2, 86, s->bodyErr ? "正文读取失败" : "邮件收取失败", TF_MID);
    String em = txtEllipsize(c, s->err, 182, TF_BODY);
    txtCenter(c, SCR_W / 2, 112, em.c_str(), TF_BODY);
    txtCenter(c, SCR_W / 2, 142, s->bodyErr ? "点按返回列表" : "点按重试  BOOT双击返回", TF_SMALL);
    return;
  }
  mailDrawRows(s, c);
  txtCenter(c, SCR_W / 2, 197, "BOOT上 PWR下 2xPWR看正文", TF_SMALL);
}

static bool mailEvent(void* p, const Event& e) {
  MailState* s = (MailState*)p;

  if (s->kb.isOpen()) {
    int r = s->kb.handleEvent(e);
    if (r == 2) {
      String v = String(s->kb.text());
      s->kb.close();
      mailApplyField(s, s->editField, v);
      return true;
    }
    if (r < 0) {
      s->kb.close();
      return true;
    }
    return r != 0;
  }

  if (e.type == Event::TICK) {
    if (s->phase == ML_LOAD) {
      mailDoLoad(s);
      return true;
    }
    if (s->phase == ML_BODY_LOAD) {
      mailDoBody(s);
      return true;
    }
    return false;
  }

  if (s->phase == ML_CFG) {
    if (e.type == Event::BACK) {
      s->phase = ML_LIST;
      return true;
    }
    if (e.type == Event::KEY || e.type == Event::KEY2 ||
        e.type == Event::CONFIRM || e.type == Event::TAP) {
      return s->cfgPanel.handle(e);
    }
    return false;
  }

  if (s->phase == ML_LOAD || s->phase == ML_BODY_LOAD) {
    if (e.type == Event::BACK) return false;   // 交给框架返回上一级
    return false;
  }

  if (s->phase == ML_BODY) {
    if (e.type == Event::BACK) {
      s->phase = ML_LIST;
      return true;
    }
    if (e.type == Event::SWIPE) {
      s->view.scrollBy(e.dy < 0 ? 4 : -4);
      return true;
    }
    if (e.type == Event::KEY) {
      s->view.scrollBy(-5);
      return true;
    }
    if (e.type == Event::KEY2) {
      s->view.scrollBy(5);
      return true;
    }
    if (e.type == Event::TAP) {
      s->view.scrollBy(e.y > 100 ? 3 : -3);
      return true;
    }
    return false;
  }

  if (e.type == Event::BACK) return false;

  if (s->phase == ML_ERR) {
    if (e.type == Event::TAP) {
      if (s->btnRefresh->box().contains(e.x, e.y)) return s->btnRefresh->activate();
      if (s->btnCfg->box().contains(e.x, e.y)) return s->btnCfg->activate();
      if (s->bodyErr) {
        s->bodyErr = false;
        s->phase = ML_LIST;
        return true;
      }
      mailStartLoad(s, true);
      return true;
    }
    return false;
  }

  // ML_LIST
  if (e.type == Event::TAP) {
    if (s->btnRefresh->box().contains(e.x, e.y)) return s->btnRefresh->activate();
    if (s->btnCfg->box().contains(e.x, e.y)) return s->btnCfg->activate();
    if (e.x >= 4 && e.x < 196 && e.y >= ML_Y0 && e.y < ML_Y0 + ML_ROWS * ML_RH) {
      int row = (e.y - ML_Y0) / ML_RH;
      int idx = s->first + row;
      if (idx >= 0 && idx < s->n) {
        s->sel = idx;
        mailEnsureVisible(s);
        mailOpenSelected(s);
        return true;
      }
    }
    return false;
  }
  if (e.type == Event::KEY) {              // BOOT 向上
    if (s->n > 0 && s->sel > 0) {
      s->sel--;
      mailEnsureVisible(s);
      return true;
    }
    return false;
  }
  if (e.type == Event::KEY2) {             // PWR 向下
    if (s->n > 0 && s->sel < s->n - 1) {
      s->sel++;
      mailEnsureVisible(s);
      return true;
    }
    return false;
  }
  if (e.type == Event::SWIPE) {
    if (s->n <= 0) return false;
    int step = e.dy < 0 ? 2 : -2;
    int ns = s->sel + step;
    if (ns < 0) ns = 0;
    if (ns >= s->n) ns = s->n - 1;
    if (ns == s->sel) return false;
    s->sel = ns;
    mailEnsureVisible(s);
    return true;
  }
  if (e.type == Event::CONFIRM) {
    if (s->n > 0) {
      mailOpenSelected(s);
      return true;
    }
    return false;
  }
  return false;
}

const App mailApp = {
  "mail", mailCreate, mailDestroy, nullptr, nullptr,
  mailDraw, mailEvent, 50
};
