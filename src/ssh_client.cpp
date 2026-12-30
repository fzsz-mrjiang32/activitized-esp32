#include "ssh_client.h"
#include <string.h>
#include <stdio.h>

namespace ssh {

// ------------------------- 小工具 -------------------------
static void putU8(std::vector<uint8_t>& v, uint8_t x) { v.push_back(x); }

static void putU32(std::vector<uint8_t>& v, uint32_t x) {
  v.push_back((uint8_t)(x >> 24));
  v.push_back((uint8_t)(x >> 16));
  v.push_back((uint8_t)(x >> 8));
  v.push_back((uint8_t)x);
}

static void putStr(std::vector<uint8_t>& v, const uint8_t* p, size_t n) {
  putU32(v, (uint32_t)n);
  v.insert(v.end(), p, p + n);
}

static void putStr(std::vector<uint8_t>& v, const std::string& s) {
  putStr(v, (const uint8_t*)s.data(), s.size());
}

static void putStr(std::vector<uint8_t>& v, const std::vector<uint8_t>& b) {
  putStr(v, b.data(), b.size());
}

static void putCStr(std::vector<uint8_t>& v, const char* s) {
  putStr(v, (const uint8_t*)s, strlen(s));
}

static uint32_t getU32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

struct Reader {
  const uint8_t* p;
  size_t n;
  size_t off;
  Reader(const std::vector<uint8_t>& v, size_t o = 0) : p(v.data()), n(v.size()), off(o) {}
  bool u8(uint8_t& x) {
    if (off + 1 > n) return false;
    x = p[off++];
    return true;
  }
  bool u32(uint32_t& x) {
    if (off + 4 > n) return false;
    x = getU32(p + off);
    off += 4;
    return true;
  }
  bool str(std::string& s) {
    uint32_t len;
    if (!u32(len)) return false;
    if (len > n - off) return false;
    s.assign((const char*)p + off, len);
    off += len;
    return true;
  }
};

static bool listHas(const std::string& list, const char* token) {
  size_t start = 0;
  const size_t tl = strlen(token);
  while (start <= list.size()) {
    size_t comma = list.find(',', start);
    if (comma == std::string::npos) comma = list.size();
    if (comma - start == tl && list.compare(start, tl, token) == 0) return true;
    start = comma + 1;
  }
  return false;
}

static std::string toHex(const uint8_t* p, size_t n) {
  static const char* k = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) {
    s.push_back(k[p[i] >> 4]);
    s.push_back(k[p[i] & 0xf]);
  }
  return s;
}

// mpint 编码（不含 4 字节长度前缀）：去掉前导 0，最高位为 1 时补一个 0 字节
static std::string mpintBody(const uint8_t* p, size_t n) {
  size_t i = 0;
  while (i < n && p[i] == 0) i++;
  if (i == n) return std::string();
  std::string out;
  if (p[i] & 0x80) out.push_back(0);
  out.append((const char*)p + i, n - i);
  return out;
}

// ------------------------- 生命周期 -------------------------
void Client::setup(const Transport& tr, RngFn rng, void* rngCtx) {
  _tr = tr;
  _rng = rng;
  _rngCtx = rngCtx;
}

void Client::resetState() {
  _err.clear();
  _fingerprint.clear();
  _vC.clear();
  _vS.clear();
  _iC.clear();
  _iS.clear();
  _seqOut = _seqIn = 0;
  _outEnc = _inEnc = _outMac = _inMac = false;
  memset(_outMacKey, 0, sizeof(_outMacKey));
  memset(_inMacKey, 0, sizeof(_inMacKey));
  _inRaw.clear();
  _rawOff = 0;
  _hdrN = 0;
  _pktLen = 0;
  _pkt.clear();
  _pktGot = 0;
  _macGot = 0;
  _inbox.clear();
  _serverChan = 0;
  _serverMaxPkt = 16384;
  _winConsumed = 0;
  _eof = false;
  _rxTotal = 0;
  _term.reset();
}

void Client::rngFill(uint8_t* out, size_t n) {
  if (_rng) {
    _rng(_rngCtx, out, n);
  } else {
    memset(out, 0, n);
  }
}

void Client::fail(const std::string& msg) {
  if (_err.empty()) _err = msg;
  _closed = true;
  _state = ST_DEAD;
  if (_tr.close) _tr.close(_tr.ctx);
}

void Client::disconnect() {
  if (!_closed && _tr.close) _tr.close(_tr.ctx);
  _closed = true;
  _state = ST_IDLE;
  _outEnc = _inEnc = _outMac = _inMac = false;
}

// ------------------------- 底层收发 -------------------------
void Client::appendRaw(const uint8_t* data, size_t n) {
  _inRaw.insert(_inRaw.end(), data, data + n);
}

void Client::compactRaw() {
  if (_rawOff == 0) return;
  if (_rawOff >= _inRaw.size()) {
    _inRaw.clear();
    _rawOff = 0;
  } else if (_rawOff >= 2048) {
    _inRaw.erase(_inRaw.begin(), _inRaw.begin() + _rawOff);
    _rawOff = 0;
  }
}

void Client::processRx() {
  while (true) {
    if (_hdrN < 4) {
      while (_hdrN < 4 && _rawOff < _inRaw.size()) {
        uint8_t b = _inRaw[_rawOff++];
        if (_inEnc) _decCtr.process(&b, 1);
        _hdr[_hdrN++] = b;
      }
      if (_hdrN < 4) break;
      _pktLen = getU32(_hdr);
      if (_pktLen < 2 || _pktLen > 35000) {
        fail("协议错误：包长度非法");
        return;
      }
      _pkt.assign(_pktLen, 0);
      _pktGot = 0;
      _macGot = 0;
    }
    if (_pktGot < _pktLen) {
      size_t avail = _inRaw.size() - _rawOff;
      size_t take = _pktLen - _pktGot;
      if (take > avail) take = avail;
      if (take > 0) {
        memcpy(_pkt.data() + _pktGot, _inRaw.data() + _rawOff, take);
        if (_inEnc) _decCtr.process(_pkt.data() + _pktGot, take);
        _rawOff += take;
        _pktGot += take;
      }
      if (_pktGot < _pktLen) break;
    }
    const int macLen = _inMac ? 32 : 0;
    if (_macGot < macLen) {
      size_t avail = _inRaw.size() - _rawOff;
      size_t take = (size_t)(macLen - _macGot);
      if (take > avail) take = avail;
      if (take > 0) {
        memcpy(_mac + _macGot, _inRaw.data() + _rawOff, take);
        _rawOff += take;
        _macGot += (int)take;
      }
      if (_macGot < macLen) break;
    }
    // MAC 校验：HMAC-SHA256(key, seq(4) || 明文包(4+len))
    if (_inMac) {
      std::vector<uint8_t> md(4 + 4 + _pktLen);
      md[0] = (uint8_t)(_seqIn >> 24);
      md[1] = (uint8_t)(_seqIn >> 16);
      md[2] = (uint8_t)(_seqIn >> 8);
      md[3] = (uint8_t)_seqIn;
      memcpy(md.data() + 4, _hdr, 4);
      memcpy(md.data() + 8, _pkt.data(), _pktLen);
      uint8_t calc[32];
      hmacSha256(_inMacKey, 32, md.data(), md.size(), calc);
      if (!ctEqual(calc, _mac, 32)) {
        fail("MAC 校验失败");
        return;
      }
    }
    const uint8_t padLen = _pkt[0];
    if (padLen < 4 || (uint32_t)padLen + 1 > _pktLen) {
      fail("协议错误：填充长度非法");
      return;
    }
    const size_t payloadLen = _pktLen - 1 - padLen;
    std::vector<uint8_t> payload(_pkt.begin() + 1, _pkt.begin() + 1 + payloadLen);
    _seqIn++;
    _hdrN = 0;
    _inbox.push_back(std::move(payload));
  }
  compactRaw();
}

bool Client::readMore(int timeoutMs) {
  if (_closed) return false;
  uint8_t tmp[2048];
  const int n = _tr.read(_tr.ctx, tmp, sizeof(tmp), timeoutMs);
  if (n > 0) {
    appendRaw(tmp, (size_t)n);
    processRx();
    return !_closed;
  }
  if (n == 0) return true;  // 超时，无数据
  fail("连接已断开");
  return false;
}

bool Client::sendPacket(const std::vector<uint8_t>& payload) {
  if (_closed) return false;
  const size_t block = _outEnc ? 16 : 8;
  const size_t base = 4 + 1 + payload.size();
  size_t padLen = block - (base % block);
  if (padLen < 4) padLen += block;
  const uint32_t pktLen = (uint32_t)(1 + payload.size() + padLen);
  std::vector<uint8_t> pkt(4 + pktLen);
  pkt[0] = (uint8_t)(pktLen >> 24);
  pkt[1] = (uint8_t)(pktLen >> 16);
  pkt[2] = (uint8_t)(pktLen >> 8);
  pkt[3] = (uint8_t)pktLen;
  pkt[4] = (uint8_t)padLen;
  if (!payload.empty()) memcpy(pkt.data() + 5, payload.data(), payload.size());
  rngFill(pkt.data() + 5 + payload.size(), padLen);

  uint8_t mac[32];
  if (_outMac) {
    std::vector<uint8_t> md(4 + pkt.size());
    md[0] = (uint8_t)(_seqOut >> 24);
    md[1] = (uint8_t)(_seqOut >> 16);
    md[2] = (uint8_t)(_seqOut >> 8);
    md[3] = (uint8_t)_seqOut;
    memcpy(md.data() + 4, pkt.data(), pkt.size());
    hmacSha256(_outMacKey, 32, md.data(), md.size(), mac);
  }
  if (_outEnc) _encCtr.process(pkt.data(), pkt.size());
  bool ok = _tr.write(_tr.ctx, pkt.data(), pkt.size());
  if (ok && _outMac) ok = _tr.write(_tr.ctx, mac, 32);
  _seqOut++;
  if (!ok) fail("发送失败");
  return ok;
}

bool Client::sendSimple(uint8_t type) {
  std::vector<uint8_t> p;
  p.push_back(type);
  return sendPacket(p);
}

bool Client::sendWindowAdjust(uint32_t add) {
  std::vector<uint8_t> p;
  p.push_back(93);
  putU32(p, _serverChan);
  putU32(p, add);
  return sendPacket(p);
}

bool Client::readRawByte(uint8_t& b, int timeoutMs,
                         const std::chrono::steady_clock::time_point& deadline) {
  auto now = std::chrono::steady_clock::now();
  if (now >= deadline) return false;
  auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
  int tmo = (int)(left > timeoutMs ? timeoutMs : left);
  if (tmo < 1) tmo = 1;
  const int n = _tr.read(_tr.ctx, &b, 1, tmo);
  if (n == 1) return true;
  if (n < 0) {
    if (_err.empty()) _err = "连接已断开";
    return false;
  }
  return readRawByte(b, timeoutMs, deadline);
}

bool Client::readVersionLine(std::string& line, int timeoutMs) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  for (int tries = 0; tries < 8; tries++) {
    std::string s;
    while (true) {
      uint8_t b;
      if (!readRawByte(b, 200, deadline)) {
        if (_err.empty()) _err = "读取服务器版本超时";
        return false;
      }
      if (b == '\n') break;
      if (b != '\r') {
        if (s.size() < 255) s.push_back((char)b);
      }
    }
    if (s.rfind("SSH-", 0) == 0) {
      line = s;
      return true;
    }
    // 其它行（注释/欢迎语）忽略
  }
  _err = "服务器未返回 SSH 版本";
  return false;
}

bool Client::waitFor(const uint8_t* types, size_t nt, std::vector<uint8_t>& out,
                     int timeoutMs) {
  auto isWanted = [&](uint8_t t) {
    for (size_t i = 0; i < nt; i++)
      if (types[i] == t) return true;
    return false;
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (true) {
    while (!_inbox.empty()) {
      std::vector<uint8_t> p = std::move(_inbox.front());
      _inbox.pop_front();
      if (p.empty()) continue;
      if (isWanted(p[0])) {
        out = std::move(p);
        return true;
      }
      handleAsync(p);
      if (_closed) return false;
    }
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      fail("等待服务器响应超时");
      return false;
    }
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    int tmo = (int)(left > 200 ? 200 : left);
    if (tmo < 1) tmo = 1;
    if (!readMore(tmo)) return false;
  }
}

bool Client::parseKexInit(const std::vector<uint8_t>& payload, std::string& kexOut) {
  // 20 | cookie(16) | 10 个 name-list | follows(1) | reserved(4)
  Reader r(payload, 17);
  std::string kex, hostkey, encCS, encSC, macCS, macSC, compCS, compSC, langCS, langSC;
  if (!r.str(kex) || !r.str(hostkey) || !r.str(encCS) || !r.str(encSC) || !r.str(macCS) ||
      !r.str(macSC) || !r.str(compCS) || !r.str(compSC) || !r.str(langCS) || !r.str(langSC))
    return false;
  kexOut.clear();
  if (listHas(kex, "curve25519-sha256")) kexOut = "curve25519-sha256";
  else if (listHas(kex, "curve25519-sha256@libssh.org")) kexOut = "curve25519-sha256@libssh.org";
  if (kexOut.empty()) {
    _err = "服务器不支持 curve25519-sha256 密钥交换";
    return false;
  }
  if (hostkey.empty()) {
    _err = "服务器未提供主机密钥算法";
    return false;
  }
  if (!listHas(encCS, "aes128-ctr") || !listHas(encSC, "aes128-ctr")) {
    _err = "服务器不支持 aes128-ctr 加密";
    return false;
  }
  if (!listHas(macCS, "hmac-sha2-256") || !listHas(macSC, "hmac-sha2-256")) {
    _err = "服务器不支持 hmac-sha2-256";
    return false;
  }
  if (!listHas(compCS, "none") || !listHas(compSC, "none")) {
    _err = "服务器不支持 none 压缩";
    return false;
  }
  return true;
}

void Client::handleAsync(const std::vector<uint8_t>& payload) {
  if (payload.empty()) return;
  const uint8_t t = payload[0];
  switch (t) {
    case 1: {  // DISCONNECT
      Reader r(payload, 1);
      uint32_t reason = 0;
      std::string desc, lang;
      r.u32(reason);
      r.str(desc);
      r.str(lang);
      fail(std::string("服务器断开连接") + (desc.empty() ? "" : (": " + desc)));
      break;
    }
    case 2:  // IGNORE
    case 3:  // UNIMPLEMENTED
    case 4:  // DEBUG
    case 7:  // EXT_INFO
    case 93: // WINDOW_ADJUST
    case 98: // CHANNEL_REQUEST (exit-status 等)
    case 99: // CHANNEL_SUCCESS
    case 100:// CHANNEL_FAILURE
      break;
    case 80: {  // GLOBAL_REQUEST：一律回复 REQUEST_FAILURE
      Reader r(payload, 1);
      std::string name;
      uint8_t want = 0;
      if (r.str(name) && r.u8(want) && want) sendSimple(82);
      break;
    }
    case 94: {  // CHANNEL_DATA
      Reader r(payload, 1);
      uint32_t recipient = 0;
      std::string data;
      if (r.u32(recipient) && r.str(data)) {
        if (!data.empty()) {
          _term.feed((const uint8_t*)data.data(), data.size());
          _rxTotal += (uint32_t)data.size();
        }
        _winConsumed += (uint32_t)data.size();
        if (_winConsumed >= 16384 && _serverChan) {
          sendWindowAdjust(_winConsumed);
          _winConsumed = 0;
        }
      }
      break;
    }
    case 95: {  // CHANNEL_EXTENDED_DATA（stderr）
      Reader r(payload, 1);
      uint32_t recipient = 0, dtype = 0;
      std::string data;
      if (r.u32(recipient) && r.u32(dtype) && r.str(data)) {
        if (!data.empty()) {
          _term.feed((const uint8_t*)data.data(), data.size());
          _rxTotal += (uint32_t)data.size();
        }
        _winConsumed += (uint32_t)data.size();
        if (_winConsumed >= 16384 && _serverChan) {
          sendWindowAdjust(_winConsumed);
          _winConsumed = 0;
        }
      }
      break;
    }
    case 96:  // CHANNEL_EOF
      _eof = true;
      break;
    case 97: {  // CHANNEL_CLOSE
      if (_serverChan) {
        std::vector<uint8_t> p;
        p.push_back(97);
        putU32(p, _serverChan);
        sendPacket(p);
      }
      _eof = true;
      fail("远程会话已关闭");
      break;
    }
    default:
      break;
  }
}

// ------------------------- 连接流程 -------------------------
bool Client::connect(const char* host, uint16_t port, const char* user, const char* pass,
                     int timeoutMs) {
  KeyAuth none;
  return connectAuth(host, port, user, pass, none, timeoutMs);
}

bool Client::connectWithKey(const char* host, uint16_t port, const char* user,
                            const KeyAuth& keyAuth, int timeoutMs) {
  return connectAuth(host, port, user, "", keyAuth, timeoutMs);
}

bool Client::connectAuth(const char* host, uint16_t port, const char* user,
                         const char* pass, const KeyAuth& keyAuth, int timeoutMs) {
  disconnect();
  resetState();
  _closed = false;
  _state = ST_IDLE;

  if (!_tr.open || !_tr.read || !_tr.write || !_tr.close) {
    _err = "网络未初始化";
    _state = ST_DEAD;
    _closed = true;
    return false;
  }
  if (!_tr.open(_tr.ctx, host, port, timeoutMs)) {
    _err = "TCP 连接失败（地址/端口/网络）";
    _state = ST_DEAD;
    _closed = true;
    return false;
  }

  // 1) 版本交换
  _vC = "SSH-2.0-Activitized_1.0";
  const std::string vcline = _vC + "\r\n";
  if (!_tr.write(_tr.ctx, (const uint8_t*)vcline.data(), vcline.size())) {
    fail("发送版本失败");
    return false;
  }
  if (!readVersionLine(_vS, timeoutMs)) {
    if (_err.empty()) _err = "版本交换失败";
    _closed = true;
    _state = ST_DEAD;
    if (_tr.close) _tr.close(_tr.ctx);
    return false;
  }

  // 2) KEXINIT
  _iC.clear();
  putU8(_iC, 20);
  uint8_t cookie[16];
  rngFill(cookie, sizeof(cookie));
  _iC.insert(_iC.end(), cookie, cookie + 16);
  putCStr(_iC, "curve25519-sha256,curve25519-sha256@libssh.org");
  putCStr(_iC, "ssh-ed25519,rsa-sha2-256,rsa-sha2-512,ssh-rsa");
  putCStr(_iC, "aes128-ctr");
  putCStr(_iC, "aes128-ctr");
  putCStr(_iC, "hmac-sha2-256");
  putCStr(_iC, "hmac-sha2-256");
  putCStr(_iC, "none");
  putCStr(_iC, "none");
  putCStr(_iC, "");
  putCStr(_iC, "");
  putU8(_iC, 0);   // first_kex_packet_follows
  putU32(_iC, 0);  // reserved
  if (!sendPacket(_iC)) return false;

  {
    const uint8_t w = 20;
    if (!waitFor(&w, 1, _iS, timeoutMs)) return false;
    std::string kexName;
    if (!parseKexInit(_iS, kexName)) {
      fail(_err);
      return false;
    }
  }

  // 3) KEX_ECDH_INIT / REPLY
  uint8_t priv[32];
  uint8_t pub[32];
  rngFill(priv, sizeof(priv));
  x25519Base(pub, priv);

  std::vector<uint8_t> init;
  init.push_back(30);
  putStr(init, pub, 32);
  if (!sendPacket(init)) return false;

  std::vector<uint8_t> reply;
  {
    const uint8_t w = 31;
    if (!waitFor(&w, 1, reply, timeoutMs)) return false;
  }
  std::string kS, qS, sig;
  {
    Reader r(reply, 1);
    if (!r.str(kS) || !r.str(qS) || !r.str(sig)) {
      fail("KEX_ECDH_REPLY 格式错误");
      return false;
    }
  }
  if (qS.size() != 32 || kS.empty()) {
    fail("KEX_ECDH_REPLY 参数非法");
    return false;
  }

  uint8_t shared[32];
  x25519(shared, priv, (const uint8_t*)qS.data());
  secureZero(priv, sizeof(priv));
  bool allZero = true;
  for (int i = 0; i < 32; i++)
    if (shared[i]) allZero = false;
  if (allZero) {
    fail("密钥交换结果非法");
    return false;
  }
  const std::string kEnc = mpintBody(shared, 32);
  secureZero(shared, sizeof(shared));

  // 4) 计算交换哈希 H
  std::vector<uint8_t> hin;
  putStr(hin, _vC);
  putStr(hin, _vS);
  putStr(hin, _iC);
  putStr(hin, _iS);
  putStr(hin, kS);
  putStr(hin, pub, 32);
  putStr(hin, (const uint8_t*)qS.data(), qS.size());
  putStr(hin, (const uint8_t*)kEnc.data(), kEnc.size());
  uint8_t H[32];
  sha256(hin.data(), hin.size(), H);
  const uint8_t* sessionId = H;

  // 主机密钥指纹
  uint8_t fp[32];
  sha256((const uint8_t*)kS.data(), kS.size(), fp);
  _fingerprint = toHex(fp, 32);

  // 5) 派生会话密钥（A~F），单轮 SHA-256 足够（输出 32 字节）
  auto derive = [&](char letter, uint8_t* out, size_t outLen) {
    std::vector<uint8_t> d;
    putStr(d, (const uint8_t*)kEnc.data(), kEnc.size());
    d.insert(d.end(), H, H + 32);
    d.push_back((uint8_t)letter);
    d.insert(d.end(), sessionId, sessionId + 32);
    uint8_t h[32];
    sha256(d.data(), d.size(), h);
    memcpy(out, h, outLen > 32 ? 32 : outLen);
  };
  uint8_t ivC2S[16], ivS2C[16], keyC2S[16], keyS2C[16], macC2S[32], macS2C[32];
  derive('A', ivC2S, 16);
  derive('B', ivS2C, 16);
  derive('C', keyC2S, 16);
  derive('D', keyS2C, 16);
  derive('E', macC2S, 32);
  derive('F', macS2C, 32);

  // 6) NEWKEYS
  if (!sendSimple(21)) return false;
  _encCtr.init(keyC2S, ivC2S);
  memcpy(_outMacKey, macC2S, 32);
  _outEnc = true;
  _outMac = true;
  {
    std::vector<uint8_t> p;
    const uint8_t w = 21;
    if (!waitFor(&w, 1, p, timeoutMs)) return false;
    if (p.empty() || p[0] != 21) {
      fail("NEWKEYS 响应错误");
      return false;
    }
  }
  _decCtr.init(keyS2C, ivS2C);
  memcpy(_inMacKey, macS2C, 32);
  _inEnc = true;
  _inMac = true;
  secureZero(keyC2S, sizeof(keyC2S));
  secureZero(keyS2C, sizeof(keyS2C));
  secureZero(macC2S, sizeof(macC2S));
  secureZero(macS2C, sizeof(macS2C));

  // 7) SERVICE_REQUEST ssh-userauth
  {
    std::vector<uint8_t> p;
    p.push_back(5);
    putCStr(p, "ssh-userauth");
    if (!sendPacket(p)) return false;
    std::vector<uint8_t> resp;
    const uint8_t w = 6;
    if (!waitFor(&w, 1, resp, timeoutMs)) return false;
  }

  // 8) 认证：优先 SD 私钥 publickey，否则密码认证
  if (keyAuth.pub && keyAuth.sign && keyAuth.ctx) {
    std::string alg;
    std::vector<uint8_t> pubBlob;
    if (!keyAuth.pub(keyAuth.ctx, alg, pubBlob) || alg.empty() || pubBlob.empty()) {
      fail("SD 私钥解析失败（仅支持未加密 Ed25519 / RSA PEM）");
      return false;
    }
    std::vector<uint8_t> prefix;
    prefix.push_back(50);
    putCStr(prefix, user);
    putCStr(prefix, "ssh-connection");
    putCStr(prefix, "publickey");
    prefix.push_back(0);  // FALSE
    putCStr(prefix, alg.c_str());
    prefix.insert(prefix.end(), pubBlob.begin(), pubBlob.end());

    std::vector<uint8_t> toSign = _iS;    // 会话 ID
    toSign.insert(toSign.end(), prefix.begin(), prefix.end());
    std::vector<uint8_t> sig;
    if (!keyAuth.sign(keyAuth.ctx, toSign.data(), toSign.size(), sig) || sig.empty()) {
      fail("SD 私钥签名失败");
      return false;
    }

    std::vector<uint8_t> sigBlob;
    putCStr(sigBlob, alg.c_str());
    putU32(sigBlob, (uint32_t)sig.size());
    sigBlob.insert(sigBlob.end(), sig.begin(), sig.end());

    std::vector<uint8_t> p = prefix;
    // prefix 中的布尔字段位于 user/service/method 之后，将其改为 TRUE(1)
    size_t flagPos = 1;
    for (int f = 0; f < 3; f++) {
      flagPos += 4;  // string 长度前缀
      uint32_t sl = ((uint32_t)p[flagPos] << 24) | ((uint32_t)p[flagPos + 1] << 16) |
                    ((uint32_t)p[flagPos + 2] << 8) | p[flagPos + 3];
      flagPos += 4 + sl;
    }
    p[flagPos] = 1;
    p.insert(p.end(), sigBlob.begin(), sigBlob.end());
    if (!sendPacket(p)) return false;

    const uint8_t w[3] = {51, 52, 60};
    std::vector<uint8_t> resp;
    if (!waitFor(w, 3, resp, timeoutMs)) return false;
    if (resp[0] == 51) {
      fail("公钥认证被拒绝（检查服务器 authorized_keys 与用户名）");
      return false;
    }
    if (resp[0] == 60) {
      // SSH_MSG_USERAUTH_PK_OK：服务器接受公钥算法，理论上应直接发带签名的请求；
      // 上面已直接带签名，此分支一般不会出现。
      fail("服务器要求二次公钥确认");
      return false;
    }
  } else {
    std::vector<uint8_t> p;
    p.push_back(50);
    putCStr(p, user);
    putCStr(p, "ssh-connection");
    putCStr(p, "password");
    p.push_back(0);  // FALSE
    putCStr(p, pass);
    if (!sendPacket(p)) return false;

    const uint8_t w[2] = {51, 52};
    std::vector<uint8_t> resp;
    if (!waitFor(w, 2, resp, timeoutMs)) return false;
    if (resp[0] == 51) {
      fail("认证失败（用户名/密码/授权码错误，或服务器不允许密码登录）");
      return false;
    }
  }

  // 9) 打开 session 通道
  uint32_t clientChan = 0;
  {
    std::vector<uint8_t> p;
    p.push_back(90);
    putCStr(p, "session");
    putU32(p, clientChan);
    putU32(p, 0x200000);  // 初始窗口 2MB
    putU32(p, 16384);     // 最大包
    if (!sendPacket(p)) return false;

    const uint8_t w[2] = {91, 92};
    std::vector<uint8_t> resp;
    if (!waitFor(w, 2, resp, timeoutMs)) return false;
    if (resp[0] == 92) {
      fail("服务器拒绝打开会话通道");
      return false;
    }
    Reader r(resp, 1);
    uint32_t recipient = 0, sender = 0, win = 0, maxPkt = 0;
    if (!r.u32(recipient) || !r.u32(sender) || !r.u32(win) || !r.u32(maxPkt)) {
      fail("通道确认格式错误");
      return false;
    }
    _serverChan = recipient;
    _serverMaxPkt = maxPkt;
    if (_serverMaxPkt > 16384) _serverMaxPkt = 16384;
    if (_serverMaxPkt < 256) _serverMaxPkt = 256;
  }
  _state = ST_READY;  // 允许 handleAsync 发送窗口调整

  // 10) pty-req（28 列 x 12 行）+ shell
  {
    std::vector<uint8_t> p;
    p.push_back(98);
    putU32(p, _serverChan);
    putCStr(p, "pty-req");
    p.push_back(0);  // want_reply = false
    putCStr(p, "xterm");
    putU32(p, Terminal::COLS);  // 终端列数
    putU32(p, 12);              // 行数
    putU32(p, 0);               // 像素宽
    putU32(p, 0);               // 像素高
    std::string modes;
    modes.push_back(0);         // TTY_OP_END
    putStr(p, modes);
    if (!sendPacket(p)) return false;
  }
  {
    std::vector<uint8_t> p;
    p.push_back(98);
    putU32(p, _serverChan);
    putCStr(p, "shell");
    p.push_back(1);  // want_reply = true
    if (!sendPacket(p)) return false;
    const uint8_t w[2] = {99, 100};
    std::vector<uint8_t> resp;
    if (!waitFor(w, 2, resp, timeoutMs)) return false;
    if (resp[0] == 100) {
      fail("服务器拒绝启动 shell");
      return false;
    }
  }
  return true;
}

// ------------------------- 运行期 -------------------------
void Client::poll() {
  if (_state != ST_READY || _closed) return;
  if (!_tr.read) return;
  uint8_t tmp[1024];
  for (int i = 0; i < 16 && !_closed; i++) {
    const int n = _tr.read(_tr.ctx, tmp, sizeof(tmp), 0);
    if (n > 0) {
      appendRaw(tmp, (size_t)n);
      processRx();
    } else if (n == 0) {
      break;
    } else {
      fail("连接已断开");
      break;
    }
  }
  while (!_inbox.empty() && !_closed) {
    std::vector<uint8_t> p = std::move(_inbox.front());
    _inbox.pop_front();
    handleAsync(p);
  }
  if (!_closed && _tr.alive && !_tr.alive(_tr.ctx)) fail("连接已断开");
  if (!_closed && _eof && _inbox.empty()) {
    // 收到 EOF 且没有更多数据：继续等 CLOSE，但允许显示输出
  }
}

bool Client::sendData(const uint8_t* data, size_t len) {
  if (_state != ST_READY || _closed) return false;
  if (!data || len == 0) return true;
  size_t chunk = (size_t)(_serverMaxPkt > 96 ? _serverMaxPkt - 64 : 1024);
  if (chunk > 4096) chunk = 4096;
  while (len > 0) {
    size_t n = len < chunk ? len : chunk;
    std::vector<uint8_t> p;
    p.reserve(5 + n + 4);
    p.push_back(94);
    putU32(p, _serverChan);
    putStr(p, data, n);
    if (!sendPacket(p)) return false;
    data += n;
    len -= n;
  }
  return true;
}

bool Client::sendLine(const char* line) {
  bool ok = true;
  if (line && line[0]) ok = sendData((const uint8_t*)line, strlen(line));
  if (ok) {
    const uint8_t cr = '\r';
    ok = sendData(&cr, 1);
  }
  return ok;
}

void Client::sendCtrlC() {
  if (_state == ST_READY && !_closed) {
    const uint8_t c = 0x03;
    sendData(&c, 1);
  }
}

void Client::sendKeepAlive() {
  if (_state != ST_READY || _closed) return;
  std::vector<uint8_t> p;
  p.push_back(80);
  putCStr(p, "keepalive@openssh.com");
  p.push_back(1);  // want_reply
  sendPacket(p);
}

}  // namespace ssh
