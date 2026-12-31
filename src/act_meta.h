#pragma once
#include <stdint.h>
#include <stddef.h>
#include "icons.h"
#include "act_module_api.h"

#ifndef ACT_META_MAX_BYTES
#define ACT_META_MAX_BYTES 2048
#endif
#ifndef ACT_ICON_BYTES
#define ACT_ICON_BYTES ICON_BYTES
#endif
#define ACT_META_FORMAT_VERSION 1u
#define ACT_ID_MAX 32
#define ACT_NAME_MAX 64
#define ACT_VERSION_MAX 32
#define ACT_AUTHOR_MAX 64
#define ACT_DESC_MAX 256
#define ACT_SHNUM_MAX 512
#define ACT_JSON_MAX_DEPTH 16
#define ACT_JSON_MAX_ACTIVE_KEYS 128

#define ACT_META_FLAG_HAS_META 0x1u
#define ACT_META_FLAG_HAS_ICON 0x2u

struct ActPkgMeta {
  char id[33];
  char name[65];
  char version[33];
  char author[65];
  char description[257];
};

static_assert(sizeof(ActPkgMeta) == 453, "ActPkgMeta byte layout");
static_assert(sizeof(((ActPkgMeta*)nullptr)->id) == 33, "id buffer 33");
static_assert(sizeof(((ActPkgMeta*)nullptr)->name) == 65, "name buffer 65");
static_assert(sizeof(((ActPkgMeta*)nullptr)->version) == 33, "version buffer 33");
static_assert(sizeof(((ActPkgMeta*)nullptr)->author) == 65, "author buffer 65");
static_assert(sizeof(((ActPkgMeta*)nullptr)->description) == 257, "description buffer 257");
static_assert(ICON_BYTES == 200 && ICON_PX == 40 && ICON_STRIDE == 5, "icon bytes must be 200");
static_assert(ACT_ICON_BYTES == ICON_BYTES, "icon bytes must be 200");
static_assert(ACT_META_MAX_BYTES >= 128 && ACT_META_MAX_BYTES <= 8192, "meta max bytes range");
static_assert(ACT_MODULE_API_VERSION >= 1u, "module api version");
static_assert(ACT_META_FORMAT_VERSION == 1u, "meta format version");

enum ActMetaStatus : uint8_t {
  ACT_META_OK = 0,
  ACT_META_NO_EMBED = 1,
  ACT_META_META_ONLY = 2,
  ACT_META_ICON_ONLY = 3,
  ACT_META_INVALID = 4,
  ACT_META_STATUS_COUNT = 5
};

enum ActMetaErr : uint16_t {
  ACT_META_ERR_OK = 0,
  ACT_META_ERR_ARG,
  ACT_META_ERR_ELF_HDR,
  ACT_META_ERR_MACHINE,
  ACT_META_ERR_SECTION_BOUNDS,
  ACT_META_ERR_SHSTR,
  ACT_META_ERR_PHDR_BOUNDS,
  ACT_META_ERR_DUP_SECTION,
  ACT_META_ERR_SECTION_TYPE,
  ACT_META_ERR_SECTION_ALLOC,
  ACT_META_ERR_SECTION_ADDR,
  ACT_META_ERR_SECTION_IN_LOAD,
  ACT_META_ERR_SECTION_SIZE,
  ACT_META_ERR_BOM,
  ACT_META_ERR_NUL,
  ACT_META_ERR_UTF8,
  ACT_META_ERR_JSON_SYNTAX,
  ACT_META_ERR_JSON_DEPTH,
  ACT_META_ERR_JSON_DUP_KEY,
  ACT_META_ERR_JSON_TRAILING,
  ACT_META_ERR_FIELD_MISSING,
  ACT_META_ERR_FIELD_TYPE,
  ACT_META_ERR_FORMAT_VERSION,
  ACT_META_ERR_ID,
  ACT_META_ERR_NAME,
  ACT_META_ERR_VERSION,
  ACT_META_ERR_AUTHOR,
  ACT_META_ERR_DESCRIPTION,
  ACT_META_ERR_ENTRY,
  ACT_META_ERR_ABI,
  ACT_META_ERR_ICON_FIELD,
  ACT_META_ERR_COUNT
};
static_assert(ACT_META_STATUS_COUNT == 5, "meta status count");
static_assert(ACT_META_ERR_OK == 0 && ACT_META_ERR_COUNT > 1 && ACT_META_ERR_COUNT <= 64,
              "meta err range");
static_assert(ACT_SHNUM_MAX <= 512 && ACT_JSON_MAX_DEPTH >= 4, "meta parser limits");

struct ActByteReader {
  void* ctx;
  uint32_t size;
  bool (*readAt)(void* ctx, uint32_t off, uint8_t* dst, uint32_t len);
};

ActMetaStatus actMetaParseReader(const ActByteReader& r,
                                 ActPkgMeta& outMeta, uint8_t iconOut[ACT_ICON_BYTES],
                                 uint32_t& flagsOut, ActMetaErr& err);
ActMetaStatus actMetaParse(const uint8_t* buf, size_t len,
                           ActPkgMeta& outMeta, uint8_t iconOut[ACT_ICON_BYTES],
                           uint32_t& flagsOut, ActMetaErr& err);
bool actMetaIdValid(const char* id);
bool actMetaVersionValid(const char* version);
const char* actMetaErrText(ActMetaErr e);

// 通用切片 JSON 解析器：init 一次性完成全文档 UTF-8/语法/重复键/深度校验，
// 后续游标函数只在已校验切片内移动，不读超出 len 的字节。
namespace actjson {

struct Slice {
  const uint8_t* p;
  uint32_t n;
};

struct KeyRef {
  uint32_t off;
  uint32_t rawLen;
  uint32_t hash;
};

struct Parser {
  Slice in;
  size_t rootPos;
  size_t objPos;
  uint16_t err;
  uint16_t keyCount;
  uint16_t stackBase[ACT_JSON_MAX_DEPTH];
  KeyRef seen[ACT_JSON_MAX_ACTIVE_KEYS];
};

bool init(Parser& p, const uint8_t* data, size_t len);
bool nextTopObjectEnd(Parser& p);
bool nextMember(Parser& p, bool& hasMember, Slice& keyOut, size_t& valuePosOut);
bool beginObject(Parser& p, size_t& pos);
bool beginArray(Parser& p, size_t& pos);
bool nextMemberAt(Parser& p, size_t& pos, bool& hasMember,
                  Slice& keyOut, size_t& valuePosOut);
bool nextArrayItem(Parser& p, size_t& pos, bool& hasItem, size_t& valuePosOut);
bool keyEquals(Parser& p, const Slice& rawKey, const char* literal);
bool readString(Parser& p, size_t& pos, char* out, size_t cap, size_t& outLen, bool* isString);
bool readInt(Parser& p, size_t& pos, int64_t& out);
bool skipValue(Parser& p, size_t& pos);

}  // namespace actjson
