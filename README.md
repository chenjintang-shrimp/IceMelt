<h1 align="center">IceMelt</h1>

<p align="center">用 KDU 与 WinDisk 破防各类冰点 / 还原软件</p>

**WinDisk** 是内核驱动，直接构造 SCSI 请求下发到磁盘
miniport，绕过文件系统，也绕过还原软件挂在上层的过滤驱动。**KDU** 用于关闭驱动签名强制；
MELT 会先运行 KDU，再装载 WinDisk。

两者配合，在 NTFS 层面摘掉还原软件的注册表痕迹、换掉 SYSTEM
hive，然后交回给你重启。不替换任何驱动文件。

## 它做什么

```
1 预检     提权 / WinDisk 驱动就位
2-3 载驱动  先运行 kdu -dse 0，再装载 WinDisk → 定位系统卷所在磁盘
4 名单      读 targets.txt（缺省用编译内置副本）
5 摘注册项  三个设备类的 Upper/LowerFilters（只删命中项）+ 删除目标服务键；不停止服务
6 导出 hive RegSaveKeyEx(HKLM\SYSTEM) → 置干净 + 修校验和 → 结构校验
            → 从导出的副本里离线摘掉装载用的临时服务键
7 确认      列出将执行的动作，用户确认后继续
8 写回      检查 NTFS $LogFile 状态 → ntfscp 经 handle: 把 hive 写回
            \Windows\System32\config\SYSTEM；
            写入一次，不读回、不重试
8b 备份同步 同一份 hive 也写进 config\RegBack\SYSTEM（若存在），不读回
9 收尾      卸载驱动，把重启交回给你：不自动复位
```

第 5 步之后若因故中止（hive 导出或校验失败、确认被拒），活动注册表可能已经被修改。
这些改动仍可能被 Windows 写回；中止不代表系统未发生变化，也不能保证重启后的结果。

## 构建

本项目使用 xmake 作为构建系统。xmake 是正确的！强大的 lua
脚本让我能方便的实现繁重的各种乱七八糟的东西，以及烦人的驱动编译处理条件。

装好 xmake 和下面这些编译工具，一行 `xmake build` 一把梭：

```sh
pwsh -File configure.ps1                               # 检查依赖（可选，退出码可用于 CI）
xmake f --yes -p windows -a x64 --toolchain=clang-cl   # 只需一次
xmake build
```

看输出，缺啥补啥，我自认为写的很清楚。cold & dark （没有任何引人注目的颜色）代表一切正常。

| 依赖                                                                                   | 用途                                                                  |
|----------------------------------------------------------------------------------------|-----------------------------------------------------------------------|
| Visual Studio + LLVM（clang-cl）                                                       | icemelt.exe                                                           |
| Windows Driver Kit                                                                     | WinDisk.sys                                                           |
| mingw-w64 工具链（默认取 MSYS2 的 `D:\msys64\mingw64`，`MINGW_ROOT` 可指向任意发行版） | ntfs-3g 工具。需要 **msvcrt** 变体，不要 ucrt64                       |
| PowerShell（7 或系统自带的 5.1 都行）                                                  | 首次构建时探测工具链、生成 ntfs-3g 的 config.h                        |
| `third_party/KDU` submodule                                                            | kdu.exe + drv64.dll；克隆后 `git submodule update --init --recursive` |

缺 WDK / mingw-w64 / KDU 时构建会打印 `skip ...` 并继续，子工程各自独立。
`configure.ps1` 把每一项实际探测一遍（包括 mingw 用的是 msvcrt 还是 UCRT 变体），
缺什么、怎么补都直接给出。

面向 Win7 时驱动要注意工程的目标平台：`Desktop` 可选 Windows7，新的
`Windows Driver` 平台强制 Win10+。
（微软 WDK 支持矩阵里只有 10.0.19041.5738 标注支持 Win7/8/8.1 驱动开发。）

---

glibc 动态链接器有一段著名注释：

```
/* Now life is sane; we can call functions and access global data.
   Set up to use the operating system facilities, and find out from
   the operating system's program loader where to find the program
   header table in core.  Put the rest of _dl_start into a separate
   function, that way the compiler cannot put accesses to the GOT
   before ELF_DYNAMIC_RELOCATE.  */
...
/* Now life is peachy; we can do all normal operations.
   On to the real work.  */
```

你们能享受一把梭，是不知道我当初跟编译几个前置做了多少斗争。😠😡🤬

---

产物是一套可以直接拷到目标机的组合：

```
build/windows/x64/release/
├── icemelt.exe
├── icemelt-gui.exe        图形前端（可选，资产与 icemelt.exe 共用）
├── targets.txt            目标名单
├── WinDisk_x64.sys        驱动
├── kdu.exe                关 DSE
├── drv64.dll              kdu 的 provider 数据库，要和 kdu.exe 放一起
└── tools/                 ntfsfix / ntfscp / ntfs-3g-cli / mkntfs
```

单独构建某个子工程：
`cd third_party/{WinDisk,ntfs-3g} && xmake f -P . --yes ... && xmake build -P .`；
KDU 的构建工程在 `third_party/KDU.build`（源码在 `third_party/KDU` submodule
里），用法相同。

两个前端产物（`icemelt` / `icemelt-gui`）挂的是同一段 `after_build`：
**构建任意一个都会连带构建
三方子工程并把资产落位到该构建目录**（同一次 xmake 里两个一起构建时三方只跑一遍）。所以
`xmake build icemelt-gui` 单独跑也能得到完整的运行期组合。

### 打发布包

包由 xmake 自己的 `pack` 出（`xmake.lua` 末尾的 `xpack` 定义），一次跑出两个 zip：

```
dist/
├── IceMelt-v1.0.0-cli.zip       命令行前端：icemelt.exe + preflight.bat / melt.bat + 运行期资产
└── IceMelt-GUI-v1.0.0-gui.zip   图形前端：icemelt-gui.exe + 同一套运行期资产
```

```bash
xmake pack -f zip -o dist
```

包里装的不是另抄一份清单：那是各 target 的 **安装文件**（
`install_runtime_assets` + `add_installfiles`），
与 exe 旁边那套运行期组合是同一份定义，`xmake install` 也能得到同样的布局。两个包各带一份完整资产
（驱动 / kdu / 名单 / ntfs-3g 工具），目标机上只放其中一个就能跑。CLI 包里那两个
`.bat` 调的是自己
旁边的 exe（`%~dp0`），双击即用、结尾停住等按键 —— 但它们不自己弹 UAC，需要提权的动作请右键
"以管理员身份运行"。

版本号来自 `xmake.lua` 的 `set_version`（本文件里固定 `0.0.0`），发版时在 configure
阶段覆盖：

```bash
xmake f --app_version=1.2.3     # 纯数字三段；包名里的 v 是命名习惯，不进版本资源
```

同一个版本号还会被编译进 exe 的版本资源（`resource/version-*.rc.in`）：右键"属性 →
详细信息"
看到的 FileVersion / ProductVersion 就是它，所以文件属性、包名、`set_version`
三处永远一致。
configure 的值会进 xmake 的配置缓存 —— 本地试过 `--app_version` 之后想回开发态，再跑一次
`xmake f --app_version=0.0.0`。CI（`.github/workflows/build.yml`）在打 tag 时把 tag
剥成纯数字传进去，
并在打包前断言两个 exe 的版本资源就是它；打 tag 的那次运行会把两个 zip 挂到
release 草稿。

## 用法

| 命令                          | 作用                                                                                 |
|-------------------------------|--------------------------------------------------------------------------------------|
| `icemelt`                     | 命令行入口（无子命令时打印用法）；交互/点按式操作走 `icemelt-gui`                    |
| `icemelt-gui`                 | 图形前端（Dear ImGui · Win32 + D3D9）：同一套 pipeline，点按式操作，Win7 SP1 → Win11 |
| `icemelt --dump`              | 自检报告：环境 + 构建期资产 + 名单的实测存在状态，只读，可用于 CI                    |
| `icemelt --deploy-esp --yes-i-know` | 把 pre-boot melt 链铺进 ESP（mountvol → 拷贝 → 卸载，走普通文件路径）          |
| `icemelt --deploy-usb [--drive=E:] --yes-i-know` | 同一套链铺到 U 盘（可移动 FAT 卷），不碰内部引导，重启时从固件菜单选 U 盘 |
| `icemelt --deploy-esp --raw --yes-i-know` | ESP 链改走**物理盘扇区**（`\\.\PhysicalDriveN`）：不用 mountvol、不装驱动 |
| `icemelt --esp-undo=<file>` | 回放 `--raw` 写前落盘的 undo 快照（把 ESP 元数据恢复原样） |
| `icemelt --selftest-fat [--image=<file>]` | FAT 写路径自检（FatFs，合成镜像，无需管理员、不碰真实卷） |
| `icemelt --melt --yes-i-know` | 非交互执行整条链路；破坏性、不可回滚                                                 |
| `icemelt --selftest-hive`     | 校验 hive base block 偏移与校验和算法                                                |
| `icemelt --selftest-registry` | 验证过滤器摘除的写入路径                                                             |
| `icemelt --selftest-raw`      | 裸盘写入/读回判定：底层通路是硬断言，OS 通路只做分类（**只在虚拟机里跑**）           |

`--selftest-raw`、`--melt`、`--deploy-esp`、`--deploy-usb`（以及图形前端的三个动作）需要管理员权限。无需担心数字签名：程序自己会搞定。

### ESP 预启动链路（`--deploy-esp` / `--deploy-usb`）

与 `--melt` 并列的第二条通路：不写裸盘，而是把"下一次启动由 UEFI Shell 完成 melt"所需的
文件铺到一个 FAT 载体上。适合被冻结的机器 —— ESP/ U 盘都不属于被冻结的卷，普通文件写入能留住；
而 SYSTEM hive 的替换发生在 Windows 与过滤器驱动加载**之前**，绕开拦截。

两种载体，同一套 pre-boot 链：

| | `--deploy-esp` | `--deploy-esp --raw` | `--deploy-usb` |
|---|---|---|---|
| 载体 | 本机 EFI 系统分区（mountvol X: /S） | 同左，但写入走物理盘扇区 | 可移动 FAT12/16/32 卷（U 盘）；固定盘需 `--drive=E:` 显式指定 |
| 写入方式 | 文件 API（经卷栈） | `\\.\PhysicalDriveN` + FatFs（R0.15，走 C 回调读写扇区） | 文件 API |
| 被卷过滤器吞掉时 | 写入被 COW 层吸收，重启后消失 | 不经卷栈，还原软件看不到 | 不适用（U 盘不在保护范围内） |
| Shell 落位 | 替换 `\EFI\Microsoft\Boot\bootmgfw.efi`（+ 存在时的 `\EFI\Boot\BOOTX64.EFI`） | `\EFI\BOOT\BOOTX64.EFI`（可移动介质默认路径），**不碰内部引导** |
| 脚本落位 | `\EFI\Microsoft\Boot\startup.nsh` | `\EFI\BOOT\startup.nsh` |
| 原有引导 | 备份到 `\EFI\IceMelt\bootmgfw-original.efi` / `bootx64-original.efi`，脚本运行后自动还原 | 备份到 `\EFI\IceMelt\backup\*.orig`（不自动还原：还原会盖掉正在运行的 Shell） |
| 重启后 | 直接进 Windows | 脚本提示**拔掉 U 盘**（等 15 秒），否则固件可能再次从 U 盘引导 |
| 前提 | 固件条目走被替换的文件之一（`bcdedit /enum firmware` 可查） | 固件菜单能选 U 盘（BBS/F12），Secure Boot 关闭 |

**共同的第 1 步是现场生产 payload**：导出本机 `HKLM\SYSTEM` → 离线摘掉名单里的服务键与设备类
`UpperFilters`/`LowerFilters` 项（与 live 摘除共用同一语义）→ 置干净/修校验和/可加载性校验。
因为 payload 来自**运行中系统**的注册表，这两条命令都拒绝在 WinPE/WinRE 里执行（那里的
`HKLM\SYSTEM` 是恢复环境自己的 hive，盖回去就起不来了）。

**`--raw` 模式的边界与安全网**：

* **不碰分区表**：分区表只被读取（用来定位 ESP），写入只落在 FAT 元数据（FAT 表 / FSInfo /
  目录条目）与文件数据簇上 —— DfDiskLo 的 sector 影子只覆盖 MBR/GPT 那几个扇区，别去踩它。
* **FAT 由 FatFs 负责**：写路径用 ChaN 的 FatFs（R0.15 w/patch1，`third_party/FatFs` 是上游
  原文，配置取舍在 `ffconf.h`），对接的是我们自己那层"以绝对字节偏移读写扇区"的 `SectorIo`。
  早期版本是自研 FAT 写入器 —— 它是**每个簇一次系统调用**（FAT 表项逐条读、逐条写，空闲空间
  再逐簇扫一遍），500 MB 的 ESP 上实测把磁盘打到 85% 且长时间没有任何输出；换成 FatFs 后按
  扇区/簇批量下发，同一份活儿只有几百到几万次调用（`--selftest-fat` 用 I/O 计数把这条钉住）。
* **写前快照覆盖得更宽**：FatFs 写数据的过程中就会更新 FAT，所以快照把**所有**被改写的扇区
  （数据 + FAT + 目录 + FSInfo）都记进 `%TEMP%\icemelt-esp-undo.bin`，`--esp-undo=<file>` 回放
  后文件消失、FAT/目录/FSInfo 恢复原状（数据簇里残留我们的字节，对 FAT 语义无影响）。
* **脏位不会被我们弄脏**：写路径不碰 FAT[1] 的 clean-shutdown 位与 NT 的 dirty 位，写完的卷在
  Windows 看来是干净的（不会因此触发 chkdsk 修 ESP）。
* **FAT 写路径是被独立验证过的**：`--selftest-fat` 在合成镜像上跑格式化/建目录/写入/替换/日志
  回放，并用 pyfatfs（独立实现）对同一张镜像逐文件做 SHA 比对（含 LFN 目录 `\EFI\Microsoft`
  与 12 MB 大文件）。
* **原引导器备份**：做成 `\EFI\IceMelt\BOOTMGW.OLD` / `BOOTX64.OLD`（8.3 安全名，两种部署
  路径共用同一套名字），由 `startup.nsh` 在写完 hive 后自动还原。
* **FAT 写路径是被独立验证过的**：`--selftest-fat` 在合成镜像上跑写入/替换/日志回放，并用
  pyfatfs（独立实现）双向交叉验证过（含 LFN 目录 `\EFI\Microsoft` 的解析与生成）。

**U 盘模式的安全提醒**：那张盘最终会带着一份本机 SYSTEM hive（本地账户与机密都在里面），
用完自行处置。

**startup.nsh 的流程**（两种载体一致）：定位载体与 Windows 卷 → 备份原始 hive（只一次）→
覆盖 `config\SYSTEM`（失败即恢复）→ ESP 模式还原引导器 → 重启。下一轮启动就进 Windows，
过滤器与冻结服务已不在 hive 里。



**两条命令都做的四件事**（全部走普通文件路径，不装驱动、不碰裸盘）：

1. **现场生产 payload**：导出本机 `HKLM\SYSTEM` → 离线摘掉名单里的服务键与设备类
   `UpperFilters`/`LowerFilters` 项（与 live 摘除共用同一份语义）→ 置干净/修校验和/
   可加载性校验；
2. 选定载体（ESP 走 `mountvol X: /S`；U 盘走卷枚举，可移动 FAT 卷必须恰好一个或显式
   `--drive=`）并校验它是可写的 FAT 介质；
3. 备份载体上被覆盖的原有引导文件（只建一次）→ 用 UEFI Shell 覆盖 → 放 `startup.nsh`、
   `ntfs-3g.efi`、payload hive，逐个大小读回校验；
4. ESP 模式 `mountvol X: /D` 卸载（任何失败路径都保证卸载）。

**ESP 布局**：

```
\EFI\Microsoft\Boot\bootmgfw.efi   <- shellx64.efi（改名替换；NVRAM Boot#### 通常指向它）
\EFI\Boot\BOOTX64.EFI              <- 存在时一并替换（所有 Boot#### 失败时的默认回退路径）
\EFI\Microsoft\Boot\startup.nsh    <- 自动执行（Shell 规范 3.3.1：先找 shell 自身目录）
\EFI\IceMelt\ntfs-3g.efi           <- NTFS 驱动（RW 版）
\EFI\IceMelt\SYSTEM                <- 现场生产的 payload hive
\EFI\IceMelt\bootmgfw-original.efi <- 原始 bootmgfw 备份
\EFI\IceMelt\bootx64-original.efi  <- 原始 BOOTX64.EFI 备份（仅当它存在）
```

**前提与回滚**：

* **固件必须真的会去加载上面那两个被替换的文件之一**。固件**不读 BCD** —— 它按 NVRAM 的
  `BootOrder` 逐条启动，Windows 的 `Boot####` 条目通常指向
  `\EFI\Microsoft\Boot\bootmgfw.efi`；只有在所有条目都失败或不存在时，才会去走默认文件路径
  `\EFI\Boot\BOOTX64.EFI`（UEFI 规范的可移动介质默认路径，EDK2 里实现为
  `PlatformRecovery####` 默认项，仅在 `BootOptions` 全部失败后尝试）。查固件条目用：
  `bcdedit /enum firmware`。若没有任何条目指向这两个文件，先在 WinRE（疑难解答 → 命令提示符）
  修引导：`bcdboot C:\Windows /s S: /f UEFI`（`S:` = 挂好的 ESP），然后重跑 `--deploy-esp`。
  （BCD 里的 `winload.efi` 条目是 OS loader 对象，由 bootmgfw 读取 —— 那是正常结构，
  与固件引导哪个文件无关。）
* Secure Boot 必须关闭（UEFI Shell 未签名）。
* 回滚 = 进 Shell 把 `\EFI\IceMelt\bootmgfw-original.efi` 拷回 `bootmgfw.efi`（有
  `bootx64-original.efi` 的话一并拷回 `\EFI\Boot\BOOTX64.EFI`）。

输入资产在 `<exe>\gunpowder\`：`shellx64.efi`（pbatard/UEFI-Shell）、`ntfs-3g.efi`
（pbatard/ntfs-3g，RW 版）、`startup.nsh`。

### 图形前端（icemelt-gui）

`icemelt-gui.exe` 与 `icemelt.exe` 共用同一条 pipeline（不包壳子进程）。
「执行 MELT」对应 `--melt --yes-i-know`；操作具有破坏性，落盘前弹出确认框，键入 `MELT` 才能继续。

细节：

* **触摸优先**：控件命中盒按手指定尺寸（`FramePadding`/`CellPadding`/
  `TouchExtraPadding`），
  动作按钮整行可点、滚动条加宽到可直接拖；只读清单（资产表）保持紧凑行距，把纵向空间
  让给可交互区域。窗口在 150% DPI 的 1280x800 上仍然放得下。
* **配色** Catppuccin Mocha（含 1.92 新增的 `ImGuiCol_CheckboxSelectedBg` 等键位；漏一个
  就会从 `StyleColorsDark` 继承出刺眼的默认色）。
* **目标名单是动态加载的**：启动时读 `<exeDir>/targets.txt`（退回
  `config/targets.txt`，
  都没有才用编译内置名单）；运行中文件一改（大小或修改时间变化，0.5s 轮询）就自动重读并
  重新探测，也可以点"重新加载名单"手动刷新。改名单不需要重启程序。
* 启动本身只做只读探测（注册表名单 + 资产清点），不装驱动、不碰盘；驱动装载与裸盘写入
  只发生在按钮点击之后。非提权时操作按钮禁用。任务运行期间窗口拒绝关闭。
* release 构建嵌入 `requireAdministrator`（双击即 UAC）；debug 构建嵌入
  `asInvoker`，
  供宿主开发机做渲染冒烟——界面对非提权本来就做了降级，不是绕过安全检查的后门。
* 后端选 D3D9 而非 D3D11：Vista 起随系统提供，Win7 裸镜像不需要任何可再发行组件。
* 中文字形走 ImGui 1.92 的动态字形加载（不预烘焙 glyph ranges），字体按
  `%WINDIR%\Fonts` 依次尝试 msyh / Deng / simhei / simsun。

### CLI 工具的输出风格

借鉴空客A320系列/波音777/787的优良传统：如果驾驶舱里面没有什么灯亮着说明一切正常。我们同理：出错了才会有颜色。

CLI 输出按行首标记分层：`[x]` / `FAIL` / `FAILED:` → **加粗亮红**；`[!]` → 亮黄；
其余（`[*]` `[+]` …）→ 白色。两个约束：

* **重定向到文件/管道时不着色** —— 否则日志里全是转义序列。
* **只在能解析 ANSI 的终端上着色**，判定分两条路：


### 写入 SYSTEM 的风险

MELT 直接向目标路径写入导出的 hive，不再做目标内容守卫、写前预演、写后读回或重试。
`ntfscp` 报告写入成功并不能证明磁盘内容正确；写入可能损坏系统或导致无法启动。
主 hive 和存在的 RegBack 副本都会被覆盖，操作前请自行准备外部备份或虚拟机快照。

写入前仍会检查 NTFS `$LogFile` 状态；如果状态表明 Windows 持有缓存元数据，
例如快速启动留下的状态，程序会中止并提示完全关机后重试。

`ntfscp` 的直接挂载路径查找区分大小写：如果卷上的目标名与传入名称不一致，可能创建
新文件而不是覆盖原文件。请在操作前确认目标卷和路径正确。

### 不自动复位：写完自己重启

`--melt --yes-i-know` 与图形前端的 Melt 完成写入流程后结束，不会自动复位；
需要由用户自行决定何时重启。写入完成的提示不代表已读回确认磁盘内容。

基线写入和运行中的文件系统视图可能不同；普通重启后的结果取决于实际磁盘内容及系统状态，
不能仅凭程序完成写入就判断。早期版本的自动 bugcheck 路径已经移除。

### 不进内核也能查：用设备名直接读（不需要驱动）

`ntfs-3g-cli` 的一次性命令接受任意设备名，其中 `"C:"` 形式走的是低层卷访问
（`\??\C:` + `FSCTL_LOCK_VOLUME`，只锁不写）， **不需要 WinDisk 驱动、也不需要 DSE**：

```
ntfs-3g-cli.exe "\\.\C:" list:/Windows/System32/config
ntfs-3g-cli.exe "\\.\C:" resolve:/Windows/System32/config/SYSTEM
ntfs-3g-cli.exe "\\.\C:" stat:/Windows/System32/config/system
ntfs-3g-cli.exe "\\.\C:" readhead /Windows/System32/config/system D:\head.bin 4096
```

`readhead` 的 **后两个参数两种顺序都接受**（哪个是纯数字就当字节数）。

这几条 **全是只读的**（`NTFS_MNT_RDONLY`，不重放日志、不清 dirty 标记、一个字节都不写），所以可以在
**起不来的机器**上用 WinRE 的命令行跑，直接看清卷上到底有什么、真实名字是什么。



## 拦截模型的实证：sector 层只影子引导区，"还原"发生在卷/文件层

对 DeepFreeze 8.63 的三枚驱动做了全量逆向（Ghidra headless 全函数反编译），并在冻结的Win7
与 Win10 上做了 A/B 实测（完全不走任何旁路、只走普通 `IoCallDriver`
的版本，melt照常落盘），拦截模型如下：

| 层                                  | 组件         | 干什么                                                                                                                 | 对本工具的影响                                                                                           |
|-------------------------------------|--------------|------------------------------------------------------------------------------------------------------------------------|----------------------------------------------------------------------------------------------------------|
| sector 层（端口驱动 dispatch hook） | DfDiskLo.sys | **只影子引导结构**：MBR 盘 = LBA0；GPT 盘 = LBA0 + GPT 头 + 分区表数组，copy-on-write 进内存（RAM-only，每 boot 重建） | **无** —— 数据区读写被它的 stub 原样转交原始 dispatch，hive/RegBack/dirty 标记的路径上没有 sector 级拦截 |
| 卷/文件层                           | DeepFrz.sys  | 真正的"还原"：普通写 COW 进它的隐藏磁盘存储，重启丢弃；**没有 SRB 能力**                                               | **无** —— 端口层裸写在它的视野之外，绕它不靠任何钩子                                                     |
| 文件系统层                          | DFFilter.sys | 观察 + 机器账户保护                                                                                                    | 无                                                                                                       |

推论： **本工具不需要绕过任何钩子**。WinDisk 的 SRB 天然从还原软件的视野下面穿过
——早期版本曾实现过一套从 hooker 内存记录里"救回原始 dispatch"的 bypass，上述实测证明它对
hive 写入多余，已经整体删除（留档于 git 历史）。

**唯一的边界**：别碰 MBR/GPT 分区表几个扇区 —— 那是唯一被 sector
影子覆盖的区域，写它会被内存影子吞掉（会话内读回自洽、重启蒸发）。本工具不碰它们（也正因如此，那些"必须改
MBR才能杀冰点"的传说与本工具无关）。

## 写入与重启

MELT 修改活动注册表并将导出的 SYSTEM hive 写入裸盘，供后续启动使用。
删除目标服务键不会停止已加载的驱动，它们可能一直运行到重启。
写入过程没有自动恢复机制，也不做写后读回验证；错误可能留下不可启动的系统。
程序不会自动复位，请在了解风险后自行决定何时重启。

## NTFS 相关杂物

### 读回"一大片连续的 0x00"意味着什么（`info:<path>`）

NTFS 的属性有 **两个**长度字段，而 **读到 `initialized_size` 之外返回零**；runlist
里的 **hole
（LCN == -1）同样返回零**。所以"读回来有一大段连续的零"有两种可能，光比内容永远分不清：

| 现象                                  | 成因                                                        |
|---------------------------------------|-------------------------------------------------------------|
| 磁盘上 `initialized_size < data_size` | 数据没被写到"已初始化"区之外 → 那一段按 NTFS 语义就是零     |
| runlist 里有 **hole**                 | 洞按 NTFS 语义就是零                                        |
| 整段是**旧内容**                      | 按磁盘上的映射读到了**别的簇**（映射没更新 / 分配到了别处） |

所以新增了 `info:<path>`（只读直接挂载），把 **磁盘上那个 inode** 的关键字段与
runlist 打印出来：

```
data_size=12111872 initialized_size=... compressed_size=...
resident=0 flags(sparse=0 compressed=0 encrypted=0)
runlist: N run(s), M hole run(s), K cluster(s) allocated (cluster=4096)
  vcn=0        lcn=123456     len=100
  vcn=100      lcn=-1         len=572   <-- HOLE (reads as zeros)
  ...
```

需要排查时，可以手动使用 `ntfs-3g-cli` 的 `info:<path>` 命令查看这些信息；
MELT 不会在写后自动采集它们。

顺带记两个从源码里读到的前提（都在 vendored 的 ntfs-3g 里）：

* `NTFS_BUF_SIZE = 8192` —— `ntfscp` 对 12 MB 文件要调 **1478 次**
  `ntfs_attr_pwrite`；
* `attrib.c` 在处理"写跨越 `initialized_size`"时会 **把空隙补零**（
  `ntfs_attr_fill_zero`）并把
  `initialized_size` 推到 `pos + count`。所以有两个长度字段可能不一致。

另外确认了一件事：`ntfscp` 的 `-f` 是 `--force`，`-m` 才是 `--minfragments`；我们传的是
`-f -v`，
所以走的是 `ntfs_attr_truncate_solid()`（HOLES_NO）， **不是**那条自研 runlist 分配
（`find_best_runs` / `assign_runlist`）的路径 —— 那条路会直接改属性的 runlist
而不写数据，
是另一个值得警惕的坑，但我们没走。

> 实际上这个功能是额外的。早期出现过一个乱七八糟的情况，那就是写入的时候老是只写一点点就没了（类似于下面几行的那个4701），至于根本原因，后面会讲。

### `record:<path>`：MFT 记录法证倾倒（谁最后写了这条记录）

当 `initialized_size` 出现一个 **任何合法写入者都产生不了的值**（例如 4701 ——
拷贝循环只会写`0` 或 `8192` 的倍数，truncate 只写 `0`/`newsize`
/对齐值）时，解析后的字段已经不够用了，只有 **字节本身**能定案。`record:<path>`
（只读直接挂载）把那条 MFT 记录倾倒出来：

* 记录头（magic/序号/链接数/`bytes_in_use`/`base_record_ref`）；
* 逐属性布局：类型、长度、驻留与否、非驻留的 `alloc/data/init` 三个原始长度字段；
* `$STANDARD_INFORMATION` 的 **四个时间戳** —— 那是"最后写入者"的笔迹（ntfs-3g
  关路径与
  Windows 内核/还原软件写的值与字段次序都不同）；
* 头 256 字节十六进制倾倒（布局错位/半新半旧肉眼可辨）。

需要时可手动运行该命令；MELT 不会自动把记录倾倒进日志。

## 名单维护

`targets.txt`：构建期复制到 exe 旁边，运行时也可以直接改 exe 旁边那份。

```
# 语法：<名称>|<显示名>
#   # 开头 = 该条被禁用（保留在文件里但不会被处理）
DeepFrz|冰点还原（主驱动）
DfDiskLo|冰点还原（磁盘下过滤）
DFServ|冰点还原（服务）
SWFreeze|希沃冰点还原
#SWFrzAlbendazole|希沃冰点还原（备用）
PsVFilt|影子系统 PowerShadow
PsLFilt|影子系统 PowerShadow
```

只放注册项名（过滤器项名 / 服务键名），不放文件路径。注意一下编码问题，如果输出是乱码就换个编码（UTF8/GBK都可以试试看）

## FAQ

### 运行时

**支持哪些系统？有什么前提条件？**
Windows 7 SP1（要带 SHA-2 补丁）可以直接用。Windows 10 / 11 这类较新的系统，必须先关掉VBS
与 HVCI（内存完整性）—— 在「Windows 安全中心 → 设备安全性 →
内核隔离」里可以一并关闭，这是这一切实施的必要条件。同时关掉其它安全软件与 Windows
Defender 的实时保护（病毒和威胁防护里）。

**启动修复报 `BadPatch` / "A patch is preventing the system from starting"？**
启动修复可能提示补丁状态或注册表不完整。MELT 不会读回确认写入结果；请使用外部备份
或虚拟机快照恢复，并在恢复环境中独立检查磁盘与 SYSTEM hive。

**`--selftest-raw` 报 `FAIL uncached FS read-back mismatch at byte 0: 0xA5`？**
先分清那条读回走的是哪条路：

| 报告行                                      | 通路                                                          | 判据                                 |
|---------------------------------------------|---------------------------------------------------------------|--------------------------------------|
| `raw pre-read` / `raw read-back`            | WinDisk 驱动 → 磁盘 miniport                                  | 硬断言：写必须真的落到那些物理偏移上 |
| `OS read-back (file-system path, uncached)` | 文件系统（`FILE_FLAG_NO_BUFFERING` 只绕缓存，**不绕过滤器**） | 分类，不是断言                       |

机器处于冻结状态（冰点/影子系统这类卷过滤器在文件系统之下截住写）时，两条路
**必然**
不一致：驱动能把磁盘改成 B，文件系统仍然看到 A。这正是过滤器在工作的证据 —— 也是
melt 依赖的"绕过上层"通道。所以现在 OS 侧读到 A 会被判定为 `a volume filter is holding
the original blocks`，只有"既不是 A 也不是 B"才报 FAIL。

**环境屏说 `Source tree ... not present (deployed bundle)`？**
那是正常的。`third_party/`、`config/` 那些是 **构建期**资产；把它们拷到目标机的
release 目录里没有它们，运行时用的也不是它们（运行时只用 exe 旁边的
`WinDisk_x64.sys` / `kdu.exe` / `drv64.dll` / `targets.txt` / `tools`）。源码树不在时
只报这一行，而不是刷 6 条"缺失"故障。

**`--melt` 跑完重启后进不去系统？**
写入未正确落盘、基线与运行中系统不一致、被移除的过滤项为启动所需，或其他启动组件
受影响，都可能导致启动失败。MELT 不做写后读回，日志中的写入完成不证明 hive 完整。
请在恢复环境中检查磁盘、hive 与启动配置，必要时使用外部备份或虚拟机快照恢复。

**HKCU 的 hive 导出报 `1314`？**
`RegSaveKeyEx` 需要 `SE_BACKUP_NAME`，即便导出的是自己账户的 hive —— 所以
`--selftest-hive`也要提权（这也是为什么它不能在普通命令行里跑）。

**重启后没看到磁盘检查或系统起不来？**
不要仅凭是否出现磁盘检查判断写入结果。请在恢复环境中检查卷和启动所需文件；冻结点之后
新增的文件也可能只存在于还原软件的增量区，未出现在裸盘基线中。

**没有交互界面了？**
CLI 只做命令行工具：每条子命令跑完打印报告就退出，不依赖任何终端能力 —— Windows 7
的原生
conhost 也能完整工作。需要点按式操作时用图形前端 `icemelt-gui`（同一份 pipeline）。

### 构建时

**`skip KDU ...` / `skip ntfs-3g tools ...`？**
KDU 需要 `git submodule update --init --recursive`；ntfs-3g 需要 mingw-w64
工具链 ——
MSYS2 里是 `pacman -S mingw-w64-x86_64-gcc`，或者用 `MINGW_ROOT` 指向别的发行版。

**只删了某个子工程的产物，`xmake build` 不补建？**
子工程挂在 icemelt 的链接步骤后面。用 `xmake build -r`，或进子目录单独构建。

**驱动在 Win7 上不加载？**
`dumpbin /headers WinDisk_x64.sys` 应为 `6.01 subsystem version`；显示 `10.00`
说明是
`ICEMELT_WDK_WINVER=win10` 构建的。

## 许可

以 **GPL-3.0-or-later** 发布，见 `LICENSE`。第三方组件：`ntfs-3g`
（GPL-2.0-or-later）、
`KDU`（MIT，submodule）、`WinDisk`（本项目）、`Dear ImGui`（MIT），均与 GPLv3 兼容。

## 免责声明

涉及内核驱动加载与裸盘写入，误用可导致数据损坏或系统无法启动。仅在你有权操作的机器与磁盘上
使用。MELT 不做写后读回，也没有自动恢复机制；写入出错后系统状态可能未知。
操作前请自行准备外部备份或虚拟机快照。程序不会自动复位。

## 后记

丙午年农历八月初二，项目业已落地。循其本，乃发于 2025，亦可朔至 2024
年八月。期间，承蒙各路大神指点，历经波折，或行时停，亦有巧思，亦遇困难，所幸始得 AI
之力，项目方成。

忆当初，以此发家，理论研究，亦有成果，可惜未成气候，也未出成品，以愚不擅 ui 编程，遂搁置。

几周之前，偶知
ftxui，眼前一亮，跃跃欲试，亦成气候，颇为顺手，遂得动力，重拾旧业，继续开发。高一学业繁忙，只得抽出暇余，断断续续，勉力为之，今日成也。

燕雀安知鸿鹄之志哉？余之志，不在高中一“多媒体管理员”，每日浑浑噩噩，为讲台所绊，为琐事所扰，碌碌无为，虚度光阴。余之志，在星辰大海！底层开发，操作系统，人工智能，网络安全。遂入软件开发之业，苦练竞赛，研工程之技巧，领算法之精髓，攀技术之高峰，潜底层之深海。三年磨一剑，以此，纪念我初中未竟之梦，破开束缚电教自由操作的厚厚坚冰。

也愿，以我之毅力，我之勇气，我之决心，破开附着于我心中的，那层坚冰。破茧成蝶，融冰成水，IceMelt，由此得名。

chenjintang-shrimp/沧粟虾，
2026年9月12日
