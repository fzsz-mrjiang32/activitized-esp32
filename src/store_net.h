#pragma once
#include <stdint.h>
#include <stddef.h>
#include "store_proto.h"

// 固件 HTTPS 商店索引拉取（含 HTTP 状态与长度上限检查）
StoreErr storeFetchIndexHttps(const char* finalIndexUrl, StoreItemMeta* items,
                             uint16_t maxItems, uint16_t& outCount, char* errDetail, size_t cap);

// 固件 SD POSIX PkgFs 与流式 HTTPS 包下载器接口表
PkgFs makeSdPkgFs();
StoreDownloader makeHttpsStoreDownloader();

// 生产 StoreInspectHooks 的两个只读实现
bool sdHookElfPrecheck(void* ctx, const char* appPath);
ActMetaStatus sdHookReadMeta(void* ctx, const char* appPath,
                             ActPkgMeta& meta, uint8_t icon[ACT_ICON_BYTES], ActMetaErr& metaErr);
