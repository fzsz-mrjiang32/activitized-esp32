#include "ssh_key.h"
#include "store.h"
#include <SD_MMC.h>
#include <psa/crypto.h>
#include <stdio.h>
#include <string.h>

namespace {

void putSshStr(std::vector<uint8_t>& v, const uint8_t* p, size_t n) {
  v.push_back((uint8_t)(n >> 24));
  v.push_back((uint8_t)(n >> 16));
  v.push_back((uint8_t)(n >> 8));
  v.push_back((uint8_t)n);
  v.insert(v.end(), p, p + n);
}

int b64val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

bool base64Decode(const String& in, std::vector<uint8_t>& out) {
  out.clear();
  uint32_t acc = 0;
  int bits = 0;
  for (int i = 0; i < (int)in.length(); i++) {
    char c = in[i];
    if (c == '=' || c == '\r' || c == '\n' || c == ' ') continue;
    int v = b64val(c);
    if (v < 0) return false;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back((uint8_t)(acc >> bits));
    }
  }
  return out.size() > 16;
}

String pemBody(const String& pem, const char* beginTag, const char* endTag) {
  int b = pem.indexOf(beginTag);
  if (b < 0) return "";
  b += (int)strlen(beginTag);
  int e = pem.indexOf(endTag, b);
  if (e < 0) return "";
  return pem.substring(b, e);
}

// OpenSSH private key v1 读取器（仅明文 none/none）
struct SshReader {
  const uint8_t* p;
  size_t n, off;
  SshReader(const uint8_t* d, size_t l) : p(d), n(l), off(0) {}
  bool u32(uint32_t& v) {
    if (off + 4 > n) return false;
    v = ((uint32_t)p[off] << 24) | ((uint32_t)p[off + 1] << 16) |
        ((uint32_t)p[off + 2] << 8) | p[off + 3];
    off += 4;
    return true;
  }
  bool str(const uint8_t*& s, size_t& l) {
    uint32_t v;
    if (!u32(v) || v > n - off) return false;
    s = p + off;
    l = v;
    off += v;
    return true;
  }
};

bool parseOpenSshEd25519(const std::vector<uint8_t>& der, SshKey& out) {
  static const char* kMagic = "openssh-key-v1";
  if (der.size() < 16 || memcmp(der.data(), kMagic, 15) != 0 || der[15] != 0) return false;
  SshReader r(der.data() + 16, der.size() - 16);
  const uint8_t* s; size_t sl;
  uint32_t nkeys;
  if (!r.str(s, sl) || sl != 4 || memcmp(s, "none", 4) != 0) return false;  // cipher
  if (!r.str(s, sl) || sl != 4 || memcmp(s, "none", 4) != 0) return false;  // kdf
  if (!r.str(s, sl) || sl != 0) return false;                                // kdfoptions
  if (!r.u32(nkeys) || nkeys != 1) return false;
  if (!r.str(s, sl)) return false;                                           // public key blob
  if (!r.str(s, sl) || sl < 8) return false;                                 // private section
  SshReader pr(s, sl);
  uint32_t c1, c2;
  if (!pr.u32(c1) || !pr.u32(c2) || c1 != c2) return false;                  // checkint
  const uint8_t* kt; size_t ktl;
  const uint8_t* pub; size_t publ;
  const uint8_t* priv; size_t privl;
  if (!pr.str(kt, ktl) || ktl != 11 || memcmp(kt, "ssh-ed25519", 11) != 0) return false;
  if (!pr.str(pub, publ) || publ != 32) return false;
  if (!pr.str(priv, privl) || privl < 32) return false;
  out.type = SshKey::ED25519;
  out.der.assign(priv, priv + 32);   // 32 字节 seed
  return true;
}

// 极简 ASN.1 TLV
struct Tlv { uint8_t tag; const uint8_t* val; size_t len; const uint8_t* next; };
bool tlv(const uint8_t* p, size_t n, Tlv& t) {
  if (n < 2 || p[0] == 0) return false;
  t.tag = p[0];
  size_t idx = 1;
  size_t l = 0;
  if (p[1] & 0x80) {
    int cnt = p[1] & 0x7F;
    if (cnt < 1 || cnt > 4 || (size_t)(idx + cnt) >= n) return false;
    for (int i = 0; i < cnt; i++) l = (l << 8) | p[idx++];
  } else l = p[1];
  idx++;
  if (l > n - idx) return false;
  t.val = p + idx;
  t.len = l;
  t.next = p + idx + l;
  return true;
}

std::vector<uint8_t> stripLeadingZero(const uint8_t* p, size_t n) {
  size_t i = 0;
  while (i + 1 < n && p[i] == 0) i++;
  return std::vector<uint8_t>(p + i, p + n);
}

// 从 PSA 导出的 RSA SubjectPublicKeyInfo 中提取 n、e，构造 ssh-rsa 公钥 blob
bool rsaSpkiToSshPub(const std::vector<uint8_t>& spki, std::vector<uint8_t>& blob) {
  Tlv top, alg, bits, seq, nInt, eInt;
  if (!tlv(spki.data(), spki.size(), top) || top.tag != 0x30) return false;
  if (!tlv(top.val, top.len, alg) || alg.tag != 0x30) return false;
  if (!tlv(alg.next, (size_t)(top.next - alg.next), bits) || bits.tag != 0x03) return false;
  if (bits.len < 2 || bits.val[0] != 0) return false;
  const uint8_t* rp = bits.val + 1;
  size_t rn = bits.len - 1;
  if (!tlv(rp, rn, seq) || seq.tag != 0x30) return false;
  if (!tlv(seq.val, seq.len, nInt) || nInt.tag != 0x02) return false;
  if (!tlv(nInt.next, (size_t)(seq.next - nInt.next), eInt) || eInt.tag != 0x02) return false;
  auto n = stripLeadingZero(nInt.val, nInt.len);
  auto e = stripLeadingZero(eInt.val, eInt.len);
  blob.clear();
  putSshStr(blob, (const uint8_t*)"ssh-rsa", 7);
  putSshStr(blob, e.data(), e.size());
  putSshStr(blob, n.data(), n.size());
  return true;
}

}  // namespace

bool sshKeyLoadFile(const String& path, SshKey& out) {
  out.clear();
  if (!sdReady()) return false;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f || f.isDirectory()) { if (f) f.close(); return false; }
  String pem;
  static const size_t kMaxPem = 8192;
  size_t n = f.size();
  if (n == 0 || n > kMaxPem) { f.close(); return false; }
  pem.reserve(n);
  uint8_t buf[256];
  while (f.available()) {
    int got = f.read(buf, sizeof(buf));
    if (got <= 0) break;
    pem.concat((const char*)buf, got);
  }
  f.close();

  if (pem.indexOf("BEGIN OPENSSH PRIVATE KEY") >= 0) {
    std::vector<uint8_t> der;
    if (!base64Decode(pemBody(pem, "-----BEGIN OPENSSH PRIVATE KEY-----",
                              "-----END OPENSSH PRIVATE KEY-----"), der)) return false;
    if (!parseOpenSshEd25519(der, out)) return false;
    out.path = path.c_str();
    Serial.printf("[ssh] loaded Ed25519 key: %s\n", path.c_str());
    return true;
  }
  if (pem.indexOf("BEGIN RSA PRIVATE KEY") >= 0) {
    if (!base64Decode(pemBody(pem, "-----BEGIN RSA PRIVATE KEY-----",
                              "-----END RSA PRIVATE KEY-----"), out.der)) return false;
    out.type = SshKey::RSA;
    out.path = path.c_str();
    Serial.printf("[ssh] loaded RSA PKCS#1 key: %s\n", path.c_str());
    return true;
  }
  if (pem.indexOf("BEGIN PRIVATE KEY") >= 0) {
    if (!base64Decode(pemBody(pem, "-----BEGIN PRIVATE KEY-----",
                              "-----END PRIVATE KEY-----"), out.der)) return false;
    out.type = SshKey::RSA;
    out.path = path.c_str();
    Serial.printf("[ssh] loaded PKCS#8 key: %s\n", path.c_str());
    return true;
  }
  Serial.printf("[ssh] unsupported/encrypted key: %s\n", path.c_str());
  return false;
}

bool sshKeyPublic(const SshKey& key, std::string& algOut, std::vector<uint8_t>& pubBlobOut) {
  algOut.clear();
  pubBlobOut.clear();
  psa_crypto_init();
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_key_id_t kid = 0;
  if (key.type == SshKey::ED25519) {
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_TWISTED_EDWARDS));
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attr, PSA_ALG_PURE_EDDSA);
    if (psa_import_key(&attr, key.der.data(), key.der.size(), &kid) != PSA_SUCCESS) return false;
    uint8_t pub[32];
    size_t pubLen = 0;
    bool ok = psa_export_public_key(kid, pub, sizeof(pub), &pubLen) == PSA_SUCCESS && pubLen == 32;
    psa_destroy_key(kid);
    if (!ok) return false;
    algOut = "ssh-ed25519";
    putSshStr(pubBlobOut, (const uint8_t*)"ssh-ed25519", 11);
    putSshStr(pubBlobOut, pub, 32);
    return true;
  }
  if (key.type == SshKey::RSA) {
    psa_set_key_type(&attr, PSA_KEY_TYPE_RSA_KEY_PAIR);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&attr, PSA_ALG_RSA_PKCS1V15_SIGN(PSA_ALG_SHA_256));
    if (psa_import_key(&attr, key.der.data(), key.der.size(), &kid) != PSA_SUCCESS) return false;
    uint8_t spki[1024];
    size_t spkiLen = 0;
    psa_status_t st = psa_export_public_key(kid, spki, sizeof(spki), &spkiLen);
    psa_destroy_key(kid);
    if (st != PSA_SUCCESS) return false;
    std::vector<uint8_t> spk(spki, spki + spkiLen);
    if (!rsaSpkiToSshPub(spk, pubBlobOut)) return false;
    algOut = "rsa-sha2-256";
    return true;
  }
  return false;
}

bool sshKeySign(const SshKey& key, const uint8_t* data, size_t len,
                std::vector<uint8_t>& sigOut) {
  sigOut.clear();
  psa_crypto_init();
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_key_id_t kid = 0;
  if (key.type == SshKey::ED25519) {
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_TWISTED_EDWARDS));
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attr, PSA_ALG_PURE_EDDSA);
    if (psa_import_key(&attr, key.der.data(), key.der.size(), &kid) != PSA_SUCCESS) return false;
    uint8_t sig[64];
    size_t sigLen = 0;
    bool ok = psa_sign_message(kid, PSA_ALG_PURE_EDDSA, data, len, sig, sizeof(sig), &sigLen)
              == PSA_SUCCESS && sigLen == 64;
    psa_destroy_key(kid);
    if (!ok) return false;
    sigOut.assign(sig, sig + 64);
    return true;
  }
  if (key.type == SshKey::RSA) {
    uint8_t hash[32];
    psa_hash_compute(PSA_ALG_SHA_256, data, len, hash, sizeof(hash), nullptr);
    psa_set_key_type(&attr, PSA_KEY_TYPE_RSA_KEY_PAIR);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_RSA_PKCS1V15_SIGN(PSA_ALG_SHA_256));
    if (psa_import_key(&attr, key.der.data(), key.der.size(), &kid) != PSA_SUCCESS) return false;
    uint8_t sig[512];
    size_t sigLen = 0;
    psa_status_t st = psa_sign_hash(kid, PSA_ALG_RSA_PKCS1V15_SIGN(PSA_ALG_SHA_256),
                                    hash, sizeof(hash), sig, sizeof(sig), &sigLen);
    psa_destroy_key(kid);
    if (st != PSA_SUCCESS) return false;
    sigOut.assign(sig, sig + sigLen);
    return true;
  }
  return false;
}
