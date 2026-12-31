#pragma once
#include <stdint.h>

namespace actelf {
namespace wire {

static constexpr uint16_t ET_DYN = 3;
static constexpr uint16_t EM_XTENSA = 94;
static constexpr uint8_t ELFCLASS32 = 1;
static constexpr uint8_t ELFDATA2LSB = 1;
static constexpr uint8_t EV_CURRENT = 1;

static constexpr uint32_t PT_LOAD = 1;
static constexpr uint32_t PT_DYNAMIC = 2;
static constexpr uint32_t PT_INTERP = 3;
static constexpr uint32_t PF_X = 1;
static constexpr uint32_t PF_W = 2;
static constexpr uint32_t PF_R = 4;

static constexpr uint16_t SHN_UNDEF = 0;
static constexpr uint32_t SHT_PROGBITS = 1;
static constexpr uint32_t SHT_STRTAB = 3;
static constexpr uint32_t SHF_ALLOC = 0x2u;
static constexpr uint8_t STB_WEAK = 2;
static constexpr uint8_t STT_NOTYPE = 0;
static constexpr uint8_t STT_FUNC = 2;

static constexpr int32_t DT_NULL = 0;
static constexpr int32_t DT_NEEDED = 1;
static constexpr int32_t DT_PLTRELSZ = 2;
static constexpr int32_t DT_PLTGOT = 3;
static constexpr int32_t DT_HASH = 4;
static constexpr int32_t DT_STRTAB = 5;
static constexpr int32_t DT_SYMTAB = 6;
static constexpr int32_t DT_RELA = 7;
static constexpr int32_t DT_RELASZ = 8;
static constexpr int32_t DT_RELAENT = 9;
static constexpr int32_t DT_STRSZ = 10;
static constexpr int32_t DT_SYMENT = 11;
static constexpr int32_t DT_SONAME = 14;
static constexpr int32_t DT_REL = 17;
static constexpr int32_t DT_RELSZ = 18;
static constexpr int32_t DT_PLTREL = 20;
static constexpr int32_t DT_JMPREL = 23;
static constexpr int32_t DT_INIT_ARRAY = 25;
static constexpr int32_t DT_FINI_ARRAY = 26;
static constexpr int32_t DT_INIT_ARRAYSZ = 27;
static constexpr int32_t DT_FINI_ARRAYSZ = 28;
static constexpr int32_t DT_FLAGS = 30;
static constexpr int32_t DT_RELACOUNT = 0x6ffffff9;
static constexpr int32_t DT_XTENSA_GOT_LOC_OFF = 0x70000000;
static constexpr int32_t DT_XTENSA_GOT_LOC_SZ = 0x70000001;

static constexpr uint32_t R_XTENSA_NONE = 0;
static constexpr uint32_t R_XTENSA_32 = 1;
static constexpr uint32_t R_XTENSA_GLOB_DAT = 3;
static constexpr uint32_t R_XTENSA_RELATIVE = 5;

/* packed 结构仅描述磁盘字节布局并做 sizeof 断言；严禁直接强转指针读取字段。 */
struct __attribute__((packed)) EhdrDisk {
  uint8_t ident[16];
  uint16_t type, machine;
  uint32_t version, entry, phoff, shoff;
  uint32_t flags;
  uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct __attribute__((packed)) PhdrDisk {
  uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};
struct __attribute__((packed)) ShdrDisk {
  uint32_t name, type, flags, addr, offset, size, link, info, addralign, entsize;
};
struct __attribute__((packed)) SymDisk {
  uint32_t name, value, size;
  uint8_t info, other;
  uint16_t shndx;
};
struct __attribute__((packed)) RelaDisk { uint32_t offset, info; int32_t addend; };
struct __attribute__((packed)) DynDisk { int32_t tag; uint32_t val; };

static_assert(sizeof(EhdrDisk) == 52 && sizeof(PhdrDisk) == 32 &&
              sizeof(ShdrDisk) == 40 && sizeof(SymDisk) == 16 &&
              sizeof(RelaDisk) == 12 && sizeof(DynDisk) == 8, "ELF32 layout");
static_assert(SHT_PROGBITS == 1 && SHT_STRTAB == 3 && SHF_ALLOC == 0x2u,
              "ELF section constants");

static inline uint32_t r_sym(uint32_t info) { return info >> 8; }
static inline uint32_t r_type(uint32_t info) { return info & 0xffu; }

}  // namespace wire
}  // namespace actelf
