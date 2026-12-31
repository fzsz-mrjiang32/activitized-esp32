#include "elf_loader.h"
#include "elf_format.h"

namespace actelf {
namespace {

using namespace wire;

static constexpr uint32_t kPageSize = 0x1000u;
static constexpr uint32_t kMaxPhdrCap = 64u;
static constexpr uint32_t kMaxDynCap = 64u;
static constexpr uint32_t kMaxArgDefault = 4096u;
static constexpr uint32_t kMinStackDefault = 12u * 1024u;

struct LoadSeg {
  uint32_t offset;
  uint32_t vaddr;
  uint32_t filesz;
  uint32_t memsz;
  uint32_t flags;
};

struct DynItem {
  uint32_t tag;
  uint32_t val;
};

struct Validated {
  uint32_t entry_vaddr;
  uint32_t span_lo;
  uint32_t span_hi;
  uint32_t span_bytes;
  uint32_t load_count;
  uint32_t seg_count;
  LoadSeg segs[kMaxPhdrCap];
  uint32_t dyn_vaddr;
  uint32_t dyn_memsz;
  uint32_t dyn_file_off;
  uint32_t rela_vaddr;
  uint32_t relasz;
  uint32_t rela_file_off;
  uint32_t reloc_count;
  uint32_t symtab_vaddr;
  uint32_t symtab_file_off;
  uint32_t strtab_vaddr;
  uint32_t strtab_file_off;
  uint32_t strsz;
  uint32_t hash_vaddr;
  uint32_t nchain;
  uint32_t entry_sym_index;
};

static uint16_t rd16(const uint8_t* p) {
  return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void zero_block(void* base, uint32_t bytes) {
  uint32_t* p = reinterpret_cast<uint32_t*>(base);
  uint32_t words = bytes / 4u;
  for (uint32_t i = 0; i < words; ++i) p[i] = 0u;
}

static void clear_loaded(ElfLoadedImage* img) {
  if (!img) return;
  img->block_base = nullptr;
  img->block_size = 0;
  img->load_bias = 0;
  img->entry_addr = 0;
  img->exec_lo = 0;
  img->exec_hi = 0;
  img->span_lo_vaddr = 0;
  img->symtab_addr = 0;
  img->strtab_addr = 0;
  img->strtab_bytes = 0;
  img->sym_count = 0;
  img->loaded = false;
}

ElfError fail_with(ElfError e, ElfErrorDetail* d, uint32_t aux = 0,
                   const char* name = nullptr) {
  if (d) {
    elfClearDetail(d);
    d->code = e;
    d->aux = aux;
    if (name) {
      uint32_t i = 0;
      while (i < sizeof(d->name) - 1u && name[i] != '\0') {
        d->name[i] = name[i];
        ++i;
      }
      d->name[i] = '\0';
    }
  }
  return e;
}

bool range_in_file(uint32_t off, uint32_t len, uint32_t size) {
  return off <= size && len <= size - off;
}

/* QEMU 8.2 xtensa linux-user 未解码 muluh，故非 2 幂除法用纯移位减法完成。 */
uint32_t udivmod_u32(uint32_t a, uint32_t b, uint32_t* rem_out) {
  if (b == 0) {
    if (rem_out) *rem_out = 0;
    return 0;
  }
  uint32_t rem = 0;
  uint32_t q = 0;
  for (int i = 0; i < 32; ++i) {
    rem = (rem << 1) | (a >> 31);
    a <<= 1;
    q <<= 1;
    if (rem >= b) {
      rem -= b;
      q |= 1u;
    }
  }
  if (rem_out) *rem_out = rem;
  return q;
}

bool str_eq_bounded(const char* a, const char* b, uint32_t max_len) {
  if (!a || !b) return false;
  for (uint32_t i = 0; i < max_len; ++i) {
    if (a[i] != b[i]) return false;
    if (a[i] == '\0') return true;
  }
  return false;
}

bool cstr_has_nul(const uint8_t* p, uint32_t max_len) {
  for (uint32_t i = 0; i < max_len; ++i) {
    if (p[i] == 0) return true;
  }
  return false;
}

/* 在 PT_LOAD 文件支撑区或已映射 memsz 区间中查找完整包含 [vaddr, vaddr+len) 的段。 */
int find_seg_range(const Validated* v, uint32_t vaddr, uint32_t len,
                   bool file_backed_only) {
  for (uint32_t i = 0; i < v->seg_count; ++i) {
    const LoadSeg& s = v->segs[i];
    uint32_t span = file_backed_only ? s.filesz : s.memsz;
    if (vaddr < s.vaddr) continue;
    uint32_t rel = vaddr - s.vaddr;
    if (rel <= span && len <= span - rel) return (int)i;
  }
  return -1;
}

bool in_pf_x_filesz(const Validated* v, uint32_t addr) {
  for (uint32_t i = 0; i < v->seg_count; ++i) {
    const LoadSeg& s = v->segs[i];
    if (!(s.flags & PF_X) || s.filesz == 0 || addr < s.vaddr) continue;
    if ((addr - s.vaddr) < s.filesz) return true;
  }
  return false;
}

uint32_t get_dyn_val(const DynItem* items, uint32_t count, uint32_t tag,
                     bool* present) {
  uint32_t val = 0;
  bool found = false;
  for (uint32_t i = 0; i < count; ++i) {
    if (items[i].tag == tag) {
      found = true;
      val = items[i].val;
      break;
    }
  }
  if (present) *present = found;
  return val;
}

/* 共享结构预检：只依赖文件字节，不分配内存、不做符号外部解析。 */
ElfError validate_image(const uint8_t* data, uint32_t size,
                        const ElfLimits& lim, Validated* out,
                        ElfErrorDetail* detail) {
  for (uint32_t i = 0; i < sizeof(Validated); ++i) {
    reinterpret_cast<uint8_t*>(out)[i] = 0;
  }

  if (!data || size < 52u || size > lim.max_file_bytes) {
    return fail_with(ELF_ERR_FILE_SIZE, detail, size);
  }
  if (data[0] != 0x7fu || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') {
    return fail_with(ELF_ERR_BAD_MAGIC, detail);
  }
  if (data[4] != ELFCLASS32) return fail_with(ELF_ERR_BAD_CLASS, detail);
  if (data[5] != ELFDATA2LSB) return fail_with(ELF_ERR_BAD_ENDIAN, detail);
  if (data[6] != EV_CURRENT || rd32(data + 20) != EV_CURRENT) {
    return fail_with(ELF_ERR_BAD_VERSION, detail);
  }
  uint16_t etype = rd16(data + 16);
  uint16_t machine = rd16(data + 18);
  if (machine != EM_XTENSA) return fail_with(ELF_ERR_MACHINE, detail, machine);
  if (etype != ET_DYN) return fail_with(ELF_ERR_ELF_TYPE, detail, etype);

  uint32_t phoff = rd32(data + 28);
  uint16_t phentsize = rd16(data + 42);
  uint16_t phnum = rd16(data + 44);
  uint32_t shoff = rd32(data + 32);
  uint16_t shentsize = rd16(data + 46);
  uint16_t shnum = rd16(data + 48);
  uint32_t e_entry = rd32(data + 24);

  if (phentsize != 32u || phnum == 0 || phnum > lim.max_phnum ||
      phnum > kMaxPhdrCap || !range_in_file(phoff, 0, size) ||
      (uint32_t)phnum > (size - phoff) / 32u) {
    return fail_with(ELF_ERR_PHDR, detail, phnum);
  }
  if (shnum != 0) {
    if (shentsize != 40u || !range_in_file(shoff, 0, size) ||
        (uint32_t)shnum * 40u > (size - shoff)) {
      return fail_with(ELF_ERR_SECTION_BOUNDS, detail, shnum);
    }
  }

  uint32_t dyn_count = 0;
  uint32_t dyn_ph_vaddr = 0, dyn_ph_memsz = 0, dyn_ph_offset = 0;
  bool has_pf_x = false;
  uint32_t load_count = 0;

  for (uint16_t i = 0; i < phnum; ++i) {
    uint32_t off = phoff + (uint32_t)i * 32u;
    uint32_t p_type = rd32(data + off + 0);
    uint32_t p_offset = rd32(data + off + 4);
    uint32_t p_vaddr = rd32(data + off + 8);
    uint32_t p_filesz = rd32(data + off + 16);
    uint32_t p_memsz = rd32(data + off + 20);
    uint32_t p_flags = rd32(data + off + 24);
    uint32_t p_align = rd32(data + off + 28);

    if (p_type == PT_INTERP) {
      return fail_with(ELF_ERR_INTERP, detail, (uint32_t)i);
    }
    if (p_type == PT_DYNAMIC) {
      ++dyn_count;
      dyn_ph_vaddr = p_vaddr;
      dyn_ph_memsz = p_memsz;
      dyn_ph_offset = p_offset;
      continue;
    }
    if (p_type != PT_LOAD) continue;
    if (p_filesz > p_memsz) {
      return fail_with(ELF_ERR_SEGMENT_SIZE, detail, (uint32_t)i);
    }
    if (p_memsz == 0) continue;
    ++load_count;
    if (load_count > lim.max_load_segments || load_count > kMaxPhdrCap) {
      return fail_with(ELF_ERR_SEGMENT_LIMIT, detail, load_count);
    }
    if (!range_in_file(p_offset, p_filesz, size)) {
      return fail_with(ELF_ERR_SEGMENT_BOUNDS, detail, (uint32_t)i);
    }
    if ((p_vaddr & 3u) != 0 || (p_offset & 3u) != 0) {
      return fail_with(ELF_ERR_ALIGNMENT, detail, (uint32_t)i);
    }
    if (p_align != 0) {
      if ((p_align & (p_align - 1u)) != 0 ||
          (((p_vaddr ^ p_offset) & (p_align - 1u)) != 0)) {
        return fail_with(ELF_ERR_ALIGNMENT, detail, (uint32_t)i);
      }
    }
    uint32_t end_v = p_vaddr + p_memsz;
    if (p_memsz > 0xffffffffu - p_vaddr || end_v > 0xfffff000u) {
      return fail_with(ELF_ERR_ADDR_OVERFLOW, detail, (uint32_t)i);
    }
    if (p_flags & PF_X) has_pf_x = true;

    LoadSeg& s = out->segs[load_count - 1u];
    s.offset = p_offset;
    s.vaddr = p_vaddr;
    s.filesz = p_filesz;
    s.memsz = p_memsz;
    s.flags = p_flags;
  }

  if (load_count == 0 || !has_pf_x) {
    return fail_with(ELF_ERR_NO_LOAD, detail, load_count);
  }
  out->seg_count = load_count;
  out->load_count = load_count;

  uint32_t span_lo = 0xffffffffu;
  uint32_t span_hi = 0;
  for (uint32_t i = 0; i < load_count; ++i) {
    uint32_t lo = out->segs[i].vaddr & ~(kPageSize - 1u);
    uint32_t raw_end = out->segs[i].vaddr + out->segs[i].memsz;
    uint32_t hi = (raw_end + kPageSize - 1u) & ~(kPageSize - 1u);
    if (lo < span_lo) span_lo = lo;
    if (hi > span_hi) span_hi = hi;
  }
  uint32_t span_bytes = span_hi - span_lo;
  if (span_bytes == 0 || span_bytes > lim.max_image_bytes) {
    return fail_with(ELF_ERR_MEMORY_LIMIT, detail, span_bytes);
  }
  for (uint32_t i = 0; i < load_count; ++i) {
    uint32_t a0 = out->segs[i].vaddr;
    uint32_t a1 = a0 + out->segs[i].memsz;
    for (uint32_t j = i + 1u; j < load_count; ++j) {
      uint32_t b0 = out->segs[j].vaddr;
      uint32_t b1 = b0 + out->segs[j].memsz;
      if (a0 < b1 && b0 < a1) {
        return fail_with(ELF_ERR_SEGMENT_OVERLAP, detail, i);
      }
    }
  }

  if (dyn_count == 0) return fail_with(ELF_ERR_DYNAMIC_MISSING, detail);
  if (dyn_count != 1 || dyn_ph_memsz % 8u != 0 || dyn_ph_memsz == 0) {
    return fail_with(ELF_ERR_DYNAMIC_BOUNDS, detail, dyn_count);
  }
  int dyn_seg_idx = find_seg_range(out, dyn_ph_vaddr, dyn_ph_memsz, true);
  if (dyn_seg_idx < 0) {
    return fail_with(ELF_ERR_DYNAMIC_BOUNDS, detail, dyn_ph_vaddr);
  }
  const LoadSeg& dyn_seg = out->segs[dyn_seg_idx];
  uint32_t dyn_file_off = dyn_seg.offset + (dyn_ph_vaddr - dyn_seg.vaddr);
  if (!range_in_file(dyn_file_off, dyn_ph_memsz, size)) {
    return fail_with(ELF_ERR_DYNAMIC_BOUNDS, detail, dyn_file_off);
  }
  (void)dyn_ph_offset;
  uint32_t dyn_entries = dyn_ph_memsz / 8u;
  if (dyn_entries < 2u || dyn_entries > lim.max_dynamic_entries ||
      dyn_entries > kMaxDynCap) {
    return fail_with(ELF_ERR_DYNAMIC_MISSING, detail, dyn_entries);
  }

  DynItem items[kMaxDynCap];
  uint32_t item_count = 0;
  bool saw_null = false;
  for (uint32_t k = 0; k < dyn_entries; ++k) {
    uint32_t off = dyn_file_off + k * 8u;
    uint32_t tag = rd32(data + off);
    uint32_t val = rd32(data + off + 4);
    if (tag == (uint32_t)DT_NULL) {
      saw_null = true;
      break;
    }
    if (tag == (uint32_t)DT_NEEDED) {
      return fail_with(ELF_ERR_DYNAMIC_NEEDED, detail, tag);
    }
    switch (tag) {
      case (uint32_t)DT_PLTGOT:
      case (uint32_t)DT_HASH:
      case (uint32_t)DT_STRTAB:
      case (uint32_t)DT_SYMTAB:
      case (uint32_t)DT_RELA:
      case (uint32_t)DT_RELASZ:
      case (uint32_t)DT_RELAENT:
      case (uint32_t)DT_STRSZ:
      case (uint32_t)DT_SYMENT:
      case (uint32_t)DT_SONAME:
      case (uint32_t)DT_FLAGS:
      case (uint32_t)DT_RELACOUNT:
      case (uint32_t)DT_XTENSA_GOT_LOC_OFF:
      case (uint32_t)DT_XTENSA_GOT_LOC_SZ:
        items[item_count].tag = tag;
        items[item_count].val = val;
        ++item_count;
        break;
      case (uint32_t)DT_PLTRELSZ:
      case (uint32_t)DT_INIT_ARRAY:
      case (uint32_t)DT_INIT_ARRAYSZ:
      case (uint32_t)DT_FINI_ARRAY:
      case (uint32_t)DT_FINI_ARRAYSZ:
        if (val != 0) return fail_with(ELF_ERR_DYNAMIC_TAG, detail, tag);
        break;
      default:
        return fail_with(ELF_ERR_DYNAMIC_TAG, detail, tag);
    }
  }
  if (!saw_null) return fail_with(ELF_ERR_DYNAMIC_MISSING, detail, item_count);

  /* 单例 tag 重复且值不同拒绝，避免歧义。 */
  for (uint32_t i = 0; i < item_count; ++i) {
    uint32_t t = items[i].tag;
    if (t == (uint32_t)DT_RELACOUNT) continue;
    for (uint32_t j = i + 1u; j < item_count; ++j) {
      if (items[j].tag == t && items[j].val != items[i].val) {
        return fail_with(ELF_ERR_DYNAMIC_TAG, detail, t);
      }
    }
  }

  bool has_rela = false, has_relasz = false, has_relaent = false;
  bool has_hash = false, has_strtab = false, has_symtab = false, has_strsz = false;
  uint32_t rela_vaddr = get_dyn_val(items, item_count, (uint32_t)DT_RELA, &has_rela);
  uint32_t relasz = get_dyn_val(items, item_count, (uint32_t)DT_RELASZ, &has_relasz);
  uint32_t relaent = get_dyn_val(items, item_count, (uint32_t)DT_RELAENT, &has_relaent);
  uint32_t hash_vaddr = get_dyn_val(items, item_count, (uint32_t)DT_HASH, &has_hash);
  uint32_t strtab_vaddr = get_dyn_val(items, item_count, (uint32_t)DT_STRTAB, &has_strtab);
  uint32_t symtab_vaddr = get_dyn_val(items, item_count, (uint32_t)DT_SYMTAB, &has_symtab);
  uint32_t strsz = get_dyn_val(items, item_count, (uint32_t)DT_STRSZ, &has_strsz);
  bool has_syment = false;
  uint32_t syment = get_dyn_val(items, item_count, (uint32_t)DT_SYMENT, &has_syment);

  if (has_relaent && relaent != 12u) {
    return fail_with(ELF_ERR_RELA_FORMAT, detail, relaent);
  }
  uint32_t rela_rem = 0;
  uint32_t reloc_count = udivmod_u32(relasz, 12u, &rela_rem);
  if ((has_rela && relasz == 0) || (has_relasz && !has_rela) || rela_rem != 0) {
    return fail_with(ELF_ERR_RELA_FORMAT, detail, relasz);
  }
  if (reloc_count > lim.max_relocs) {
    return fail_with(ELF_ERR_RELA_FORMAT, detail, reloc_count);
  }
  uint32_t rela_file_off = 0;
  if (relasz > 0) {
    int ri = find_seg_range(out, rela_vaddr, relasz, true);
    if (ri < 0) return fail_with(ELF_ERR_DYNAMIC_BOUNDS, detail, rela_vaddr);
    rela_file_off = out->segs[ri].offset + (rela_vaddr - out->segs[ri].vaddr);
    if (!range_in_file(rela_file_off, relasz, size)) {
      return fail_with(ELF_ERR_DYNAMIC_BOUNDS, detail, rela_vaddr);
    }
  }

  if (!has_symtab || !has_strtab || !has_strsz || strtab_vaddr == 0 || strsz == 0 ||
      strsz > lim.max_strtab_bytes || (has_syment && syment != 16u)) {
    return fail_with(ELF_ERR_SYMBOL_TABLE, detail, strsz);
  }
  int sym_seg_idx = find_seg_range(out, symtab_vaddr, 16u, true);
  int str_seg_idx = find_seg_range(out, strtab_vaddr, strsz, true);
  if (sym_seg_idx < 0 || str_seg_idx < 0) {
    return fail_with(ELF_ERR_SYMBOL_TABLE, detail, symtab_vaddr);
  }
  uint32_t symtab_file_off = out->segs[sym_seg_idx].offset +
                             (symtab_vaddr - out->segs[sym_seg_idx].vaddr);
  uint32_t strtab_file_off = out->segs[str_seg_idx].offset +
                             (strtab_vaddr - out->segs[str_seg_idx].vaddr);

  uint32_t nchain = 0;
  if (has_hash) {
    if (find_seg_range(out, hash_vaddr, 8u, true) < 0) {
      return fail_with(ELF_ERR_SYMBOL_TABLE, detail, hash_vaddr);
    }
    int hseg = find_seg_range(out, hash_vaddr, 8u, true);
    uint32_t hash_file_off = out->segs[hseg].offset +
                             (hash_vaddr - out->segs[hseg].vaddr);
    if (!range_in_file(hash_file_off, 8u, size)) {
      return fail_with(ELF_ERR_SYMBOL_TABLE, detail, hash_vaddr);
    }
    nchain = rd32(data + hash_file_off + 4);
  } else {
    if (strtab_vaddr >= symtab_vaddr && (strtab_vaddr - symtab_vaddr) % 16u == 0) {
      nchain = (strtab_vaddr - symtab_vaddr) / 16u;
    }
  }
  if (nchain == 0 || nchain > lim.max_symbols || nchain > 0xffffffffu / 16u) {
    return fail_with(ELF_ERR_SYMBOL_TABLE, detail, nchain);
  }
  uint32_t sym_bytes = nchain * 16u;
  int sym_full_seg = find_seg_range(out, symtab_vaddr, sym_bytes, true);
  if (sym_full_seg < 0 || sym_full_seg != sym_seg_idx) {
    return fail_with(ELF_ERR_SYMBOL_TABLE, detail, nchain);
  }

  /* 全量预检 dynsym 字符串边界与 NUL，并定位唯一已定义入口符号。 */
  const char* entry_name = "act_module_entry";
  bool found_entry = false;
  uint32_t entry_value = 0;
  uint32_t entry_index = 0;
  for (uint32_t i = 0; i < nchain; ++i) {
    uint32_t soff = symtab_file_off + i * 16u;
    if (!range_in_file(soff, 16u, size)) {
      return fail_with(ELF_ERR_SYMBOL_TABLE, detail, i);
    }
    uint32_t st_name = rd32(data + soff + 0);
    uint32_t st_value = rd32(data + soff + 4);
    uint8_t st_info = data[soff + 12];
    uint16_t st_shndx = rd16(data + soff + 14);
    if (st_name >= strsz) {
      return fail_with(ELF_ERR_SYMBOL_TABLE, detail, st_name);
    }
    const uint8_t* sp = data + strtab_file_off + st_name;
    if (!cstr_has_nul(sp, strsz - st_name)) {
      return fail_with(ELF_ERR_SYMBOL_TABLE, detail, st_name);
    }
    bool match = str_eq_bounded(reinterpret_cast<const char*>(sp), entry_name, 64);
    if (match) {
      if (st_shndx == SHN_UNDEF) {
        continue;
      }
      if (found_entry) {
        return fail_with(ELF_ERR_SYMBOL_TABLE, detail, i);
      }
      found_entry = true;
      entry_value = st_value;
      entry_index = i;
      uint8_t st_type = st_info & 0x0fu;
      if (st_type != STT_FUNC && st_type != STT_NOTYPE) {
        return fail_with(ELF_ERR_ENTRY_TYPE, detail, st_type);
      }
      if ((st_value & 1u) != 0) {
        return fail_with(ELF_ERR_ENTRY_TYPE, detail, st_value);
      }
      if (!in_pf_x_filesz(out, st_value)) {
        return fail_with(ELF_ERR_ENTRY_RANGE, detail, st_value);
      }
    }
  }
  if (!found_entry) {
    return fail_with(ELF_ERR_ENTRY_NOT_FOUND, detail, 0);
  }
  if (e_entry != 0 && !in_pf_x_filesz(out, e_entry)) {
    return fail_with(ELF_ERR_ENTRY_RANGE, detail, e_entry);
  }

  /* 预检所有重定位项的目标范围与类型白名单；外部符号解析留到 elfLoad。 */
  for (uint32_t r = 0; r < reloc_count; ++r) {
    uint32_t roff = rela_file_off + r * 12u;
    uint32_t r_offset = rd32(data + roff + 0);
    uint32_t r_info = rd32(data + roff + 4);
    uint32_t sym_idx = r_info >> 8;
    uint32_t r_type = r_info & 0xffu;

    bool target_ok = false;
    if ((r_offset & 3u) == 0) {
      for (uint32_t s = 0; s < out->seg_count; ++s) {
        const LoadSeg& seg = out->segs[s];
        if (seg.memsz < 4u || r_offset < seg.vaddr) continue;
        uint32_t rel = r_offset - seg.vaddr;
        if (rel <= seg.memsz - 4u) {
          target_ok = true;
          break;
        }
      }
    }
    if (!target_ok) {
      return fail_with(ELF_ERR_RELOC_BOUNDS, detail, r_offset);
    }
    if (r_type != R_XTENSA_NONE && r_type != R_XTENSA_GLOB_DAT &&
        r_type != R_XTENSA_RELATIVE) {
      return fail_with(ELF_ERR_UNSUPPORTED_RELOC, detail, r_type);
    }
    if (r_type == R_XTENSA_RELATIVE) {
      uint32_t r_addend = rd32(data + roff + 8);
      if (sym_idx != 0 || r_addend != 0) {
        return fail_with(ELF_ERR_UNSUPPORTED_RELOC, detail, r_type);
      }
    } else if (r_type == R_XTENSA_GLOB_DAT) {
      if (sym_idx >= nchain) {
        return fail_with(ELF_ERR_SYMBOL_TABLE, detail, sym_idx);
      }
    }
  }

  out->entry_vaddr = entry_value;
  out->span_lo = span_lo;
  out->span_hi = span_hi;
  out->span_bytes = span_bytes;
  out->dyn_vaddr = dyn_ph_vaddr;
  out->dyn_memsz = dyn_ph_memsz;
  out->dyn_file_off = dyn_file_off;
  out->rela_vaddr = rela_vaddr;
  out->relasz = relasz;
  out->rela_file_off = rela_file_off;
  out->reloc_count = reloc_count;
  out->symtab_vaddr = symtab_vaddr;
  out->symtab_file_off = symtab_file_off;
  out->strtab_vaddr = strtab_vaddr;
  out->strtab_file_off = strtab_file_off;
  out->strsz = strsz;
  out->hash_vaddr = hash_vaddr;
  out->nchain = nchain;
  out->entry_sym_index = entry_index;
  return ELF_OK;
}

void fill_limits(const ElfLimits* in, ElfLimits* out) {
  elfDefaultLimits(out);
  if (in) *out = *in;
}

}  // namespace

const char* elfErrorName(ElfError e) {
  switch (e) {
    case ELF_OK: return "ELF_OK";
    case ELF_ERR_BAD_MAGIC: return "ELF_ERR_BAD_MAGIC";
    case ELF_ERR_BAD_CLASS: return "ELF_ERR_BAD_CLASS";
    case ELF_ERR_BAD_ENDIAN: return "ELF_ERR_BAD_ENDIAN";
    case ELF_ERR_BAD_VERSION: return "ELF_ERR_BAD_VERSION";
    case ELF_ERR_MACHINE: return "ELF_ERR_MACHINE";
    case ELF_ERR_ELF_TYPE: return "ELF_ERR_ELF_TYPE";
    case ELF_ERR_PHDR: return "ELF_ERR_PHDR";
    case ELF_ERR_SECTION_BOUNDS: return "ELF_ERR_SECTION_BOUNDS";
    case ELF_ERR_FILE_SIZE: return "ELF_ERR_FILE_SIZE";
    case ELF_ERR_BOUNDS: return "ELF_ERR_BOUNDS";
    case ELF_ERR_NO_LOAD: return "ELF_ERR_NO_LOAD";
    case ELF_ERR_SEGMENT_BOUNDS: return "ELF_ERR_SEGMENT_BOUNDS";
    case ELF_ERR_SEGMENT_SIZE: return "ELF_ERR_SEGMENT_SIZE";
    case ELF_ERR_SEGMENT_OVERLAP: return "ELF_ERR_SEGMENT_OVERLAP";
    case ELF_ERR_SEGMENT_LIMIT: return "ELF_ERR_SEGMENT_LIMIT";
    case ELF_ERR_ALIGNMENT: return "ELF_ERR_ALIGNMENT";
    case ELF_ERR_ADDR_OVERFLOW: return "ELF_ERR_ADDR_OVERFLOW";
    case ELF_ERR_MEMORY_LIMIT: return "ELF_ERR_MEMORY_LIMIT";
    case ELF_ERR_INTERP: return "ELF_ERR_INTERP";
    case ELF_ERR_DYNAMIC_MISSING: return "ELF_ERR_DYNAMIC_MISSING";
    case ELF_ERR_DYNAMIC_BOUNDS: return "ELF_ERR_DYNAMIC_BOUNDS";
    case ELF_ERR_DYNAMIC_NEEDED: return "ELF_ERR_DYNAMIC_NEEDED";
    case ELF_ERR_DYNAMIC_TAG: return "ELF_ERR_DYNAMIC_TAG";
    case ELF_ERR_RELA_FORMAT: return "ELF_ERR_RELA_FORMAT";
    case ELF_ERR_RELOC_BOUNDS: return "ELF_ERR_RELOC_BOUNDS";
    case ELF_ERR_UNSUPPORTED_RELOC: return "ELF_ERR_UNSUPPORTED_RELOC";
    case ELF_ERR_SYMBOL_TABLE: return "ELF_ERR_SYMBOL_TABLE";
    case ELF_ERR_SYMBOL_NOT_EXPORTED: return "ELF_ERR_SYMBOL_NOT_EXPORTED";
    case ELF_ERR_ENTRY_NOT_FOUND: return "ELF_ERR_ENTRY_NOT_FOUND";
    case ELF_ERR_ENTRY_TYPE: return "ELF_ERR_ENTRY_TYPE";
    case ELF_ERR_ENTRY_RANGE: return "ELF_ERR_ENTRY_RANGE";
    case ELF_ERR_ALLOC: return "ELF_ERR_ALLOC";
    case ELF_ERR_STACK_BUDGET: return "ELF_ERR_STACK_BUDGET";
    case ELF_ERR_PREPARE_EXEC: return "ELF_ERR_PREPARE_EXEC";
    case ELF_ERR_API_ABI: return "ELF_ERR_API_ABI";
    case ELF_ERR_ARG: return "ELF_ERR_ARG";
    case ELF_ERR_BUSY: return "ELF_ERR_BUSY";
    case ELF_ERR_MEMORY_FAULT: return "ELF_ERR_MEMORY_FAULT";
    case ELF_ERR_BUDGET_EXCEEDED: return "ELF_ERR_BUDGET_EXCEEDED";
    default: return "ELF_ERR_UNKNOWN";
  }
}

const char* elfErrorText(ElfError e) {
  switch (e) {
    case ELF_OK: return "成功";
    case ELF_ERR_BAD_MAGIC: return "ELF 魔数不匹配";
    case ELF_ERR_BAD_CLASS: return "仅支持 ELF32";
    case ELF_ERR_BAD_ENDIAN: return "仅支持小端 ELF";
    case ELF_ERR_BAD_VERSION: return "ELF 版本不受支持";
    case ELF_ERR_MACHINE: return "不是 Xtensa 架构机器码";
    case ELF_ERR_ELF_TYPE: return "仅支持 ET_DYN 可加载共享镜像";
    case ELF_ERR_PHDR: return "程序头表尺寸或边界非法";
    case ELF_ERR_SECTION_BOUNDS: return "节头表边界非法";
    case ELF_ERR_FILE_SIZE: return "ELF 文件大小超限或过小";
    case ELF_ERR_BOUNDS: return "偏移或长度超出边界";
    case ELF_ERR_NO_LOAD: return "缺少可执行 PT_LOAD 段";
    case ELF_ERR_SEGMENT_BOUNDS: return "段文件数据超出文件范围";
    case ELF_ERR_SEGMENT_SIZE: return "段 filesz 大于 memsz";
    case ELF_ERR_SEGMENT_OVERLAP: return "PT_LOAD 虚拟地址区间重叠";
    case ELF_ERR_SEGMENT_LIMIT: return "PT_LOAD 段数超出限制";
    case ELF_ERR_ALIGNMENT: return "段地址对齐或 p_align 同余不满足";
    case ELF_ERR_ADDR_OVERFLOW: return "段虚拟地址加法溢出";
    case ELF_ERR_MEMORY_LIMIT: return "模块映射跨度超出内存预算";
    case ELF_ERR_INTERP: return "拒绝带 PT_INTERP 的解释器依赖";
    case ELF_ERR_DYNAMIC_MISSING: return "缺少有效 PT_DYNAMIC 或 DT_NULL";
    case ELF_ERR_DYNAMIC_BOUNDS: return "动态表不在已映射文件支撑区";
    case ELF_ERR_DYNAMIC_NEEDED: return "拒绝 DT_NEEDED 共享库依赖";
    case ELF_ERR_DYNAMIC_TAG: return "动态标签不在白名单或含不支持项";
    case ELF_ERR_RELA_FORMAT: return "DT_RELA 格式、项宽或长度非法";
    case ELF_ERR_RELOC_BOUNDS: return "重定位目标越界或未按 4 字节对齐";
    case ELF_ERR_UNSUPPORTED_RELOC: return "重定位类型不在 0/3/5 白名单";
    case ELF_ERR_SYMBOL_TABLE: return "动态符号表/字符串表/HASH 边界非法";
    case ELF_ERR_SYMBOL_NOT_EXPORTED: return "模块引用了未导出的外部符号";
    case ELF_ERR_ENTRY_NOT_FOUND: return "未找到已定义入口符号 act_module_entry";
    case ELF_ERR_ENTRY_TYPE: return "入口符号类型或地址对齐不符";
    case ELF_ERR_ENTRY_RANGE: return "入口不在可执行段文件支撑区";
    case ELF_ERR_ALLOC: return "内部可执行内存分配失败或对齐不符";
    case ELF_ERR_STACK_BUDGET: return "当前调用栈剩余空间不足";
    case ELF_ERR_PREPARE_EXEC: return "可执行内存准备或缓存同步失败";
    case ELF_ERR_API_ABI: return "ActModuleApi 指针、版本或尺寸不符";
    case ELF_ERR_ARG: return "入口参数指针或长度非法";
    case ELF_ERR_BUSY: return "模块正在运行，拒绝重入";
    case ELF_ERR_MEMORY_FAULT: return "模拟器内存访问违规（宿主映射标签）";
    case ELF_ERR_BUDGET_EXCEEDED: return "模拟器执行墙钟预算耗尽（宿主标签）";
    default: return "未知 ELF 错误";
  }
}

void elfDefaultLimits(ElfLimits* out) {
  if (!out) return;
  out->max_file_bytes = 1024u * 1024u;
  out->max_image_bytes = 512u * 1024u;
  out->min_stack_free_bytes = kMinStackDefault;
  out->max_arg_bytes = 4096u;
  out->max_phnum = 64;
  out->max_load_segments = 16;
  out->max_dynamic_entries = 64;
  out->max_relocs = 4096;
  out->max_symbols = 4096;
  out->max_strtab_bytes = 65536;
}

void elfClearDetail(ElfErrorDetail* d) {
  if (!d) return;
  d->code = ELF_OK;
  d->aux = 0;
  for (uint32_t i = 0; i < sizeof(d->name); ++i) d->name[i] = '\0';
}

ElfError elfInspect(const uint8_t* data, uint32_t size,
                    const ElfLimits* limits_or_null,
                    ElfImageInfo* out_info,
                    ElfErrorDetail* detail) {
  if (detail) elfClearDetail(detail);
  ElfLimits lim;
  fill_limits(limits_or_null, &lim);
  Validated v;
  ElfError err = validate_image(data, size, lim, &v, detail);
  if (out_info) {
    out_info->machine = data && size >= 20u ? rd16(data + 18) : 0;
    out_info->type = data && size >= 18u ? rd16(data + 16) : 0;
    out_info->file_size = size;
    out_info->image_bytes = (err == ELF_OK) ? v.span_bytes : 0;
    out_info->segment_count = (err == ELF_OK) ? v.load_count : 0;
    out_info->reloc_count = (err == ELF_OK) ? v.reloc_count : 0;
    out_info->entry_vaddr = (err == ELF_OK) ? v.entry_vaddr : 0;
  }
  return err;
}

ElfError elfLoad(const ElfPlatformHooks* hooks,
                 const ElfLimits* limits_or_null,
                 const uint8_t* data, uint32_t size,
                 const ElfExportSymbol* exports, uint32_t export_count,
                 ElfLoadedImage* out_loaded,
                 ElfErrorDetail* detail) {
  if (detail) elfClearDetail(detail);
  if (!out_loaded) return fail_with(ELF_ERR_ARG, detail);
  clear_loaded(out_loaded);
  if (!hooks || !hooks->alloc_exec || !hooks->free_exec) {
    return fail_with(ELF_ERR_ALLOC, detail);
  }

  ElfLimits lim;
  fill_limits(limits_or_null, &lim);
  Validated v;
  ElfError err = validate_image(data, size, lim, &v, detail);
  if (err != ELF_OK) return err;

  uint8_t* base = reinterpret_cast<uint8_t*>(hooks->alloc_exec(hooks->ctx, v.span_bytes, 64u));
  if (!base) return fail_with(ELF_ERR_ALLOC, detail, v.span_bytes);
  if (((uintptr_t)base & 63u) != 0) {
    hooks->free_exec(hooks->ctx, base, v.span_bytes);
    return fail_with(ELF_ERR_ALLOC, detail, v.span_bytes);
  }

  zero_block(base, v.span_bytes);
  uint32_t base_u32 = (uint32_t)(uintptr_t)base;
  uint32_t load_bias_u32 = base_u32 - v.span_lo;

  for (uint32_t i = 0; i < v.load_count; ++i) {
    const LoadSeg& s = v.segs[i];
    if (s.filesz == 0) continue;
    uint8_t* dst = base + (s.vaddr - v.span_lo);
    uint32_t copied = 0;
    while (copied + 4u <= s.filesz) {
      uint32_t word = rd32(data + s.offset + copied);
      *reinterpret_cast<uint32_t*>(dst + copied) = word;
      copied += 4u;
    }
    if (copied < s.filesz) {
      uint32_t tail = 0;
      uint32_t rem = s.filesz - copied;
      for (uint32_t b = 0; b < rem; ++b) {
        tail |= (uint32_t)data[s.offset + copied + b] << (8u * b);
      }
      *reinterpret_cast<uint32_t*>(dst + copied) = tail;
    }
  }

  const uint8_t* rela_mem = reinterpret_cast<const uint8_t*>(load_bias_u32 + v.rela_vaddr);
  for (uint32_t r = 0; r < v.reloc_count; ++r) {
    const uint8_t* rp = rela_mem + r * 12u;
    uint32_t r_offset = rd32(rp + 0);
    uint32_t r_info = rd32(rp + 4);
    uint32_t r_addend = rd32(rp + 8);
    uint32_t sym_idx = r_info >> 8;
    uint32_t r_type = r_info & 0xffu;

    uint32_t p_u32 = load_bias_u32 + r_offset;
    uint32_t* p32 = reinterpret_cast<uint32_t*>(p_u32);
    if (r_type == R_XTENSA_NONE) {
      continue;
    } else if (r_type == R_XTENSA_RELATIVE) {
      if (sym_idx != 0 || r_addend != 0) {
        hooks->free_exec(hooks->ctx, base, v.span_bytes);
        clear_loaded(out_loaded);
        return fail_with(ELF_ERR_UNSUPPORTED_RELOC, detail, r_type);
      }
      /* 加数在目标内存初值中：*P = load_bias + *P。 */
      *p32 = load_bias_u32 + (*p32);
    } else if (r_type == R_XTENSA_GLOB_DAT) {
      const uint8_t* symp = reinterpret_cast<const uint8_t*>(
          load_bias_u32 + v.symtab_vaddr + sym_idx * 16u);
      uint32_t st_name = rd32(symp + 0);
      uint32_t st_value = rd32(symp + 4);
      uint8_t st_info = symp[12];
      uint16_t st_shndx = rd16(symp + 14);
      uint32_t s_addr = 0;
      if (st_shndx != SHN_UNDEF) {
        /* 本模块已定义符号：S 必须包含 load_bias。 */
        if (st_value < v.span_lo || st_value >= v.span_hi) {
          hooks->free_exec(hooks->ctx, base, v.span_bytes);
          clear_loaded(out_loaded);
          return fail_with(ELF_ERR_SYMBOL_TABLE, detail, st_value);
        }
        s_addr = load_bias_u32 + st_value;
      } else {
        if (st_name >= v.strsz) {
          hooks->free_exec(hooks->ctx, base, v.span_bytes);
          clear_loaded(out_loaded);
          return fail_with(ELF_ERR_SYMBOL_TABLE, detail, st_name);
        }
        const char* sname = reinterpret_cast<const char*>(
            load_bias_u32 + v.strtab_vaddr + st_name);
        if (!cstr_has_nul(reinterpret_cast<const uint8_t*>(sname), v.strsz - st_name)) {
          hooks->free_exec(hooks->ctx, base, v.span_bytes);
          clear_loaded(out_loaded);
          return fail_with(ELF_ERR_SYMBOL_TABLE, detail, st_name);
        }
        bool found = false;
        if (exports) {
          for (uint32_t e = 0; e < export_count; ++e) {
            if (!exports[e].name || exports[e].address == 0 ||
                exports[e].min_api_version == 0 ||
                exports[e].min_api_version > ACT_MODULE_API_VERSION) {
              continue;
            }
            if (str_eq_bounded(sname, exports[e].name, 256u)) {
              s_addr = (uint32_t)exports[e].address;
              found = true;
              break;
            }
          }
        }
        if (!found) {
          if (((st_info >> 4) & 0x0fu) == STB_WEAK) {
            s_addr = 0;
          } else {
            ElfError ferr = fail_with(ELF_ERR_SYMBOL_NOT_EXPORTED, detail, sym_idx, sname);
            hooks->free_exec(hooks->ctx, base, v.span_bytes);
            clear_loaded(out_loaded);
            return ferr;
          }
        }
      }
      *p32 = s_addr + r_addend;
    }
  }

  ElfLoadedImage tmp;
  clear_loaded(&tmp);
  tmp.block_base = base;
  tmp.block_size = v.span_bytes;
  tmp.loaded = true;
  tmp.load_bias = (uintptr_t)load_bias_u32;
  tmp.span_lo_vaddr = v.span_lo;
  tmp.entry_addr = (uintptr_t)(load_bias_u32 + v.entry_vaddr);
  uint32_t exec_lo = 0xffffffffu;
  uint32_t exec_hi = 0;
  for (uint32_t i = 0; i < v.load_count; ++i) {
    const LoadSeg& s = v.segs[i];
    if (!(s.flags & PF_X) || s.filesz == 0) continue;
    uint32_t lo = load_bias_u32 + s.vaddr;
    uint32_t hi = lo + s.filesz;
    if (lo < exec_lo) exec_lo = lo;
    if (hi > exec_hi) exec_hi = hi;
  }
  tmp.exec_lo = (uintptr_t)exec_lo;
  tmp.exec_hi = (uintptr_t)exec_hi;
  /* v2：回填 .dynsym/.dynstr 运行期元数据，供 elfFindSymbol 使用。 */
  tmp.symtab_addr = (uintptr_t)(load_bias_u32 + v.symtab_vaddr);
  tmp.strtab_addr = (uintptr_t)(load_bias_u32 + v.strtab_vaddr);
  tmp.strtab_bytes = v.strsz;
  tmp.sym_count = v.nchain;

  if (hooks->prepare_exec && !hooks->prepare_exec(hooks->ctx, base, v.span_bytes)) {
    hooks->free_exec(hooks->ctx, base, v.span_bytes);
    return fail_with(ELF_ERR_PREPARE_EXEC, detail);
  }
  *out_loaded = tmp;
  return ELF_OK;
}

ElfError elfCallEntry(const ElfLoadedImage* img,
                      const ElfPlatformHooks* hooks_or_null_for_stack_check,
                      const ActModuleApi* api,
                      const char* arg, uint32_t arg_len,
                      int32_t* out_exit_code,
                      ElfErrorDetail* detail,
                      const ElfLimits* limits_or_null) {
  if (detail) elfClearDetail(detail);
  if (out_exit_code) *out_exit_code = 0;
  if (!img || !img->loaded || !img->block_base || !out_exit_code) {
    return fail_with(ELF_ERR_ARG, detail);
  }
  if (!api || api->abi_version < ACT_MODULE_API_VERSION ||
      api->struct_size < sizeof(ActModuleApi)) {
    return fail_with(ELF_ERR_API_ABI, detail);
  }
  const uint32_t max_arg = limits_or_null ? limits_or_null->max_arg_bytes : kMaxArgDefault;
  const uint32_t min_stack = limits_or_null ? limits_or_null->min_stack_free_bytes
                                           : kMinStackDefault;
  if (arg_len > max_arg || (arg_len > 0 && !arg)) {
    return fail_with(ELF_ERR_ARG, detail, arg_len);
  }
  if (hooks_or_null_for_stack_check && hooks_or_null_for_stack_check->stack_free_bytes) {
    uint32_t free_b = hooks_or_null_for_stack_check->stack_free_bytes(
        hooks_or_null_for_stack_check->ctx);
    if (free_b < min_stack) {
      return fail_with(ELF_ERR_STACK_BUDGET, detail, free_b);
    }
  }
  if ((img->entry_addr & 1u) != 0) {
    return fail_with(ELF_ERR_ENTRY_TYPE, detail, (uint32_t)img->entry_addr);
  }
  if (img->entry_addr < img->exec_lo || img->entry_addr >= img->exec_hi) {
    return fail_with(ELF_ERR_ENTRY_RANGE, detail, (uint32_t)img->entry_addr);
  }

  using EntryFn = int32_t (*)(const ActModuleApi*, const char*, uint32_t);
  EntryFn fn = reinterpret_cast<EntryFn>(img->entry_addr);
  int32_t rc = fn(api, arg, arg_len);
  *out_exit_code = rc;
  return ELF_OK;
}

void elfUnload(const ElfPlatformHooks* hooks, ElfLoadedImage* io_loaded) {
  if (!io_loaded) return;
  if (io_loaded->block_base && io_loaded->block_size > 0 && hooks && hooks->free_exec) {
    hooks->free_exec(hooks->ctx, io_loaded->block_base, io_loaded->block_size);
  }
  clear_loaded(io_loaded);
}

void* elfFindSymbol(const ElfLoadedImage* img, const char* name) {
  if (!img || !img->loaded || !name) return nullptr;
  if (img->symtab_addr == 0 || img->strtab_addr == 0 ||
      img->strtab_bytes == 0 || img->sym_count == 0 ||
      img->exec_lo >= img->exec_hi) {
    return nullptr;
  }
  const uint8_t* sym_base = reinterpret_cast<const uint8_t*>(img->symtab_addr);
  const uint8_t* str_base = reinterpret_cast<const uint8_t*>(img->strtab_addr);
  for (uint32_t i = 0; i < img->sym_count; ++i) {
    /* 字节读 16B Elf32_Sym（不强转），避免对齐与别名问题。 */
    const uint8_t* sp = sym_base + (uintptr_t)i * 16u;
    uint32_t st_name = (uint32_t)sp[0] | ((uint32_t)sp[1] << 8) |
                       ((uint32_t)sp[2] << 16) | ((uint32_t)sp[3] << 24);
    uint32_t st_value = (uint32_t)sp[4] | ((uint32_t)sp[5] << 8) |
                        ((uint32_t)sp[6] << 16) | ((uint32_t)sp[7] << 24);
    uint8_t st_info = sp[12];
    uint16_t st_shndx = (uint16_t)((uint16_t)sp[14] | ((uint16_t)sp[15] << 8));
    if (st_shndx == 0x0000u /* SHN_UNDEF */) continue;
    if (st_name >= img->strtab_bytes) continue;
    const char* sname = reinterpret_cast<const char*>(str_base + st_name);
    /* 名字 NUL 边界已由 validate_image 全量预检，这里只做等值比较。 */
    if (!str_eq_bounded(sname, name, 256u)) continue;
    uint8_t st_type = st_info & 0x0fu;
    if (st_type != 0x02u /* STT_FUNC */ && st_type != 0x00u /* STT_NOTYPE */) continue;
    if ((st_value & 1u) != 0) continue;
    uint32_t addr_u32 = (uint32_t)(uintptr_t)img->load_bias + st_value;
    if (addr_u32 < (uint32_t)(uintptr_t)img->exec_lo ||
        addr_u32 >= (uint32_t)(uintptr_t)img->exec_hi) {
      continue;
    }
    return reinterpret_cast<void*>((uintptr_t)addr_u32);
  }
  return nullptr;
}

ElfError elfRun(const ElfPlatformHooks* hooks,
                const ElfLimits* limits_or_null,
                const uint8_t* data, uint32_t size,
                const ElfExportSymbol* exports, uint32_t export_count,
                const ActModuleApi* api,
                const char* arg, uint32_t arg_len,
                ElfRunResult* out_result,
                ElfErrorDetail* detail) {
  if (out_result) {
    out_result->error = ELF_OK;
    out_result->exit_code = 0;
    out_result->entry_addr = 0;
    out_result->exec_lo = 0;
    out_result->exec_hi = 0;
    out_result->block_size = 0;
    out_result->entry_called = false;
  }
  ElfLoadedImage img;
  clear_loaded(&img);
  ElfError err = elfLoad(hooks, limits_or_null, data, size, exports, export_count,
                         &img, detail);
  if (err != ELF_OK) {
    if (out_result) out_result->error = err;
    elfUnload(hooks, &img);
    return err;
  }

  int32_t rc = 0;
  ElfLoadedImage keep = img;
  err = elfCallEntry(&img, hooks, api, arg, arg_len, &rc, detail, limits_or_null);
  elfUnload(hooks, &img);
  if (out_result) {
    out_result->error = err;
    out_result->exit_code = (err == ELF_OK) ? rc : 0;
    out_result->entry_addr = keep.entry_addr;
    out_result->exec_lo = keep.exec_lo;
    out_result->exec_hi = keep.exec_hi;
    out_result->block_size = keep.block_size;
    out_result->entry_called = (err == ELF_OK);
  }
  return err;
}

}  // namespace actelf
