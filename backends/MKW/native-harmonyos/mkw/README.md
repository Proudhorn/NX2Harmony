# Mario Kart World 1.8.0 (v917504)：P1 离线流水线

依据 `docs/DESIGN-MKW.md` 第 4 节。路径简称：MK = 本项目的根目录（仓库根，下面的命令都在 MK 里运行），
DUMP = 主机 dump 里这个更新的文件夹 `<dump>\updates\917504`（只读；NUP 解出的部件
`prepared\nup\0400C3F00006E000-v917504-update` 有同样的 `romfs\` 和 `exefs\`，NX2Harmony 用它）。
所有产物都在 `prepared\`、`artifacts\` 下，是游戏材料，不提交、不发布。

版本名 `mkw917504` 贯穿各脚本：`build_ohos.py --version`、`prepare_guest.sh`、`gen_embed_ohos.py` 的第 4 个参数、
`game_version.h` 的 `TOTK_GAME_DIR`（运行时表头只有 8 字节放它，写成 `mkw91750`，`loader.c` 比较前 8 字节）。
模块固定 4 个、顺序 `main subsdk0 subsdk1 sdk`（`loader.c` 在 `TOTK_GAME_MKW` 下 `NM 4`）。

## 0. 前置

- Docker 运行中；镜像 `nativegames-tools:1` 要带 unicorn（`equiv.py` 用，2.1.4）。2026-11-20 在用的那个镜像是用 NX2 的
  Dockerfile 建的（带 spirv-tools、glslang，没有 unicorn）。从本仓库重建：
  `docker build -t nativegames-tools:1 -f tools/docker/d2r.Dockerfile tools/docker`（已补上 spirv-tools、glslang-tools，
  国内网络加 `--build-arg APT_MIRROR=<镜像主机>`）；只想补 unicorn 也可以在现有镜像上加一层
  （`FROM nativegames-tools:1` + `RUN pip3 install --no-cache-dir unicorn==2.1.4`，同一个标签）。
- 宿主机 Python 3.12（`zstandard`、`lz4`、`capstone` 在用户 site-packages，**不加 `-I`**）。
- `TOTK_UPSTREAM`（`native-harmonyos\local.ohos.env`）指向 totk-android，处在 `UPSTREAM_PIN` 的提交（`prepare_guest.sh`、`build_ohos.py` 检查）。
- 下面的 docker 命令按 PowerShell 写；Git Bash 里在前面加 `MSYS_NO_PATHCONV=1`。

## 1. RomFS 打包（宿主机，纯 Python，不走 Docker 的 bind mount）

```
python -B native-harmonyos\mkw\pack_romfs_mkw.py <DUMP> <MKW 的 NUP 文件> prepared\mkw\romfs
```

| 输入 | 输出 |
|---|---|
| DUMP`\romfs\`（206,202 个文件，23.48 GB；FTP 的 `.listing` 跳过）；NUP 的目录（只读每个文件的 SHA-256，不解包） | `prepared\mkw\romfs\romfs.bin`、`index.json`（最后写；同时删掉旧的 `runtime-index.bin`） |

## 2. 改写（容器，`mkw\rewrite_mkw.py`）

第一次加 `--record`（把 Darwin 改写的映像哈希写进 `assets\expected-mkw-v917504.json` 的 `rewritten_sha256`，文件其余部分不动）；以后不加，哈希必须复现。

```
docker run --rm -v "<MK>:/repo" -v "<DUMP>/exefs:/exefs:ro" `
  nativegames-tools:1 python3 /repo/native-harmonyos/mkw/rewrite_mkw.py --exefs /exefs --out /repo/prepared/mkw/rewrite --record
```

| 输入 | 输出 |
|---|---|
| DUMP`\exefs\{main,subsdk0,subsdk1,sdk}`（LZ4 NSO 原样读，无 ZBIC，不需要 `nso_unzbic.py`）；`assets\expected-mkw-v917504.json` | `prepared\mkw\rewrite\rewritten-darwin\`（Darwin 改写）、`rewritten\`（鸿蒙改写、已去 PAC）、`rewritten\phase12-validation.json`（最后写）、`logs\`（各步日志、`equiv-<模块>.log/.tsv/.json`）、`cache\` |

步骤：1 核对 ExeFS（SHA-256、16 字节 build ID、NSO 标志 0x3F、段大小）→ 2 Darwin 改写 → 3 鸿蒙改写 → 4 两份只差 `mrs xN, tpidrro_el0 → tpidr_el0`、站点集合相同 → 5 `structck` → 6 去 PAC（只用 B 键；`pac_left` 是闸门；几秒钟，放在 `equiv` 前面，被它拦下就不白跑 `equiv`）→ **7 `equiv`**（unicorn MAX CPU 逐站点随机状态比较，0 分歧、0 个零有效站点、变异全部抓到，其中包括 LSE/LRCPC 原子站点的负对照 `raw18`，2026-11-20 的改动见 `oot\d2r\README.md` MKW 第 2–6 条；在 Darwin 映像上跑，理由见脚本头注释；通过的结果按映像、NSO、工具哈希记在 `logs\equiv-<模块>.json`，输入不变时不重跑）→ 8 写报告。

`equiv` 的进程数按容器可用 CPU 和空闲内存定（`--equiv-jobs N` 可指定）；main 可能要跑很久，看 `logs\equiv-main.log`。

`native-harmonyos\rewrite_ohos.py --version mkw917504 --android ... --exefs ... --out ...` 会把同样的参数交给本脚本（不带 `--record`）。

## 3. 运行时表（宿主机或容器，`mkw\prepare_runtime_mkw.py`）

```
python -B native-harmonyos\mkw\prepare_runtime_mkw.py --rewritten prepared\mkw\rewrite\rewritten `
  --report prepared\mkw\rewrite\rewritten\phase12-validation.json --out prepared\mkw\game-data `
  --exefs "<DUMP>\exefs"
```

| 输入 | 输出 |
|---|---|
| 第 2 步的 `rewritten\`、报告（要求 4 个模块的 `equiv` 都通过）；DUMP`\exefs`（NSO 头里的 dynsym 范围） | `prepared\mkw\game-data\runtime-tables.bin`（`nmodule` 4，版本 `mkw91750`）、`runtime-layout.json` |

容器里也一样能跑（`python3 /repo/native-harmonyos/mkw/prepare_runtime_mkw.py ... --exefs /exefs`，挂载同第 2 步）。

## 4. 客体库源文件（Git Bash，`prepare_guest.sh mkw917504`）

```
sh native-harmonyos/prepare_guest.sh mkw917504
```

| 输入 | 输出 |
|---|---|
| `prepared/mkw/rewrite/rewritten/`；`overlay/runtime/game_patches_mkw.c`（帧步进，设计 4.5）和 `tools/export_text.c`，在容器里以 `-DTOTK_GAME_MKW=1 -DGAME_NS2=1 -DTOTK_OHOS_EXPORT=1` 编译 | `prepared/mkw/x0/main.x0.bin`（带游戏补丁的 main 代码段）、`prepared/mkw/embed/{guest_images.S,guest_layout.ld,guest_modules.c,guest-manifest.json}`（4 个模块；`gen_embed_ohos.py ... mkw917504`，模块表必须和报告里验证过的一致） |

`game_patches_mkw.c` 或改写变了就重跑这一步。

## 5. 共享字体

`game_data_ohos.py` 要一个含 `manifest.json` 和 6 个 `.bfttf` 的文件夹（主机固件的共享字体，各游戏相同）。先用 OoT 那份：
把 OoT 项目的 `prepared\oot\shared-fonts` 复制到 `prepared\mkw\shared-fonts`（只读源，复制不改 OOT），或用 NX2 的 `nx2h/fonts.py` 生成。
Switch 2 的字体服务返回什么（TTF/OTF 还是 BFTTF）、`shared_font.c` 走哪个分支，是设计 8.3 的未定项。

## 6. 游戏数据（宿主机）

```
python -B native-harmonyos\game_data_ohos.py prepared\mkw\romfs prepared\mkw\shared-fonts prepared\mkw\game-data
```

| 输入 | 输出 |
|---|---|
| `prepared\mkw\romfs\index.json`、`romfs.bin`；`prepared\mkw\shared-fonts\manifest.json`；`game-data\runtime-tables.bin` 要先在（第 3 步） | `prepared\mkw\game-data\romfs-config.txt`、`shared-fonts.txt`；`prepared\mkw\romfs\runtime-index.bin` |

## 7. 原生库（宿主机）

```
python native-harmonyos\build_ohos.py --gpu vk --version mkw917504 --guest prepared\mkw\embed
```

| 输入 | 输出 |
|---|---|
| totk-android（固定提交）+ `native-harmonyos\overlay\`；`runtime\game_patches_mkw.c`、`runtime\mkw_hle.c`（`runtime_mkw_override`）；`artifacts\native-opus`、`native-vpx`、`native-dav1d`（MK 里还没有：用 `build_opus_ohos.ps1`、`build_vpx_ohos.sh`、`build_dav1d_ohos.sh` 建，或从 OoT 项目的 `artifacts` 复制同一份固定源码的产物）；第 4 步的 `embed\` | `artifacts\harmonyos-native\lib-vk\libtotk_ohos.so`、`libtotk_guest.so`（都用 `--no-undefined` 链接：有未解析符号就失败）；`compile-vk.json` |

和 OoT 共用 `artifacts\harmonyos-native`：编译参数变了的目标会自动重编，切换版本等于全量重编。

## 8. HAP（宿主机，不装机）

```
native-harmonyos\build_hap.ps1 -Tag mkw-p1
```

| 输入 | 输出 |
|---|---|
| `artifacts\harmonyos-native\lib-vk\` 的两个 `.so`；`entry\`；根目录 `build-profile.json5`（签名） | `artifacts\release\mkw-p1\totk-harmonyos-mkw-p1-signed.hap`、`audit.txt`（白名单审计，有多余条目就失败） |

包名仍是 `nx2h.u000000.oot`，P4 第一次装机前改（设计 1.3）。着色器种子是 P2 的事，P1 不需要。

## P1 验收（设计 4.8）

改写关 + `equiv` 0 分歧（报告 `equiv`）；表的映像摘要和客体库一致（`loader.c` 启动时比，离线时 `gen_embed_ohos.py` 和 `prepare_runtime_mkw.py` 都按报告核对）；两个 `.so` 无未解析符号；主机单测；`build_hap.ps1` 出 HAP、审计通过。
