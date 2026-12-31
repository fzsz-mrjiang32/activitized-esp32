# Xtensa ELF 原生模块示例

`hello.c` 演示纯 C ABI 入口 `act_module_entry(const ActModuleApi*, const char*, uint32_t)`，只通过宿主传入的 `ActModuleApi` 函数指针调用 `log_write` 与 `host_mix`。同目录的 `meta.json` 与 `icon.hex` 是内嵌元数据与 40×40 1-bit 图标源。

## 构建

```bash
# 默认：编译、strip 后注入 .act.meta 与 .act.icon，输出打包版 hello.elf
bash examples/elf_module/build.sh

# 输出不注入任何节的裸 ELF（仍可从文件管理或 elfrun 二次确认运行）
bash examples/elf_module/build.sh --bare

# 指定输出目录与工具链目录：
OUT_DIR=/tmp/mod-out XTENSA_TOOLCHAIN_DIR=/opt/xtensa-esp/bin bash examples/elf_module/build.sh
# XTENSA_GCC 支持完整路径或 PATH 中的裸命令名：
XTENSA_GCC=xtensa-esp32s3-elf-gcc PATH=/opt/xtensa-esp/bin:$PATH bash examples/elf_module/build.sh
```

产物为 `OUT_DIR/hello.elf`（默认在仓库 `.pio/elf-examples/`，ELF32 / 小端 / `EM_XTENSA=94` / `ET_DYN`）。构建使用 `-shared -fPIC -nostdlib` 预设，不引入 `DT_NEEDED` 或未定义外部函数符号。

打包版先 `strip --strip-debug --remove-section=.comment`，再用 `objcopy --add-section` 与 `--set-section-flags ...=contents,readonly,noload` 加入 `.act.meta` 与 `.act.icon`。这两节是 `SHT_PROGBITS`、不带 `SHF_ALLOC`、`sh_addr=0`，不会被加载器映射进可执行 RAM。

## 在设备上运行

- 直接把 `hello.elf` 放进 SD 卡 `/.act.data/modules/`：应用管理器可识别名称/版本/图标；裸 ELF（`--bare`）会标为“未封装”，仍可点进运行页二次确认后执行。
- 通过应用管理器「导入」或商店「下载」安装：必须两节齐全且 `abi=1`、ELF 预检通过才会入库。
- 手工复制等价命令（`icon.bin` 由 `icon.hex` 去空白后转二进制）：

```bash
xtensa-esp32s3-elf-objcopy \
  --add-section .act.meta=meta.json --set-section-flags .act.meta=contents,readonly,noload \
  --add-section .act.icon=icon.bin --set-section-flags .act.icon=contents,readonly,noload \
  hello.stripped.elf hello_demo.elf
```

安全边界：ESP32-S3 无 MMU，模块运行期无内存隔离且无数字签名，只运行来源可信的模块；PSRAM 不可执行，代码与数据映射块只从内部可执行 RAM 分配。
