#pragma once
#include <Arduino.h>

// 极简 IMAP over TLS（993）收件：只取最新 N 封的 From/Subject/Date，可再取单封正文。
// 账号保存在 NVS "mail"（host/port/user/pass），密码使用邮箱“授权码”。

struct MailConfig {
  String host = "imap.qq.com";
  uint16_t port = 993;
  String user;
  String pass;
};

struct MailHeader {
  int seq = 0;          // IMAP 序号（用于取正文）
  String from;
  String subject;
  String date;
};

void mailLoadConfig(MailConfig& cfg);
void mailSaveConfig(const MailConfig& cfg);

// 阻塞收取最新邮件头部（按序号升序写入 out，最多 max 封；total 返回邮箱总数）
bool mailFetchHeaders(const MailConfig& cfg, MailHeader* out, int max, int& count, int& total, String& err);

// 阻塞获取指定序号的邮件正文（已做 base64/quoted-printable 解码与 UTF-8 清洗）
bool mailFetchBody(const MailConfig& cfg, int seq, String& out, String& err);
