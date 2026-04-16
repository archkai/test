# Project ZCarve - 详细技术栈说明书

本技术栈文档基于"高性能原生应用"和"尽量不造轮子"的原则，为 ZFS 数据灾难恢复软件的开发提供全栈框架指南。

## 1. 核心解析计算引擎 (Core Engine)

ZFS 数据恢复最致命的瓶颈在于海量并行 I/O 吞吐以及数据解压与哈希算力。因此，内核必须使用支持底层数据结构映射和极致内存性能的系统级开发语言。

* **首选语言**: `C++ 20` 或 `Rust`
  * **C++ 的优势**: 能够无缝兼容 `OpenZFS` 庞大且复杂的 C 风格 Struct 宏定义，可直接通过结构体进行内存偏移匹配，大幅降低数据协议翻译时的错误率。
  * **Rust 的优势**: 如果从零重构，Rust 的内存安全性可以彻底消灭指针溢出引发的崩溃（对于需要连续十几小时高强度扫描垃圾扇区数据的恢复软件来说，崩溃非常致命）。推荐参考 `zfs-rs` 的 Rust 实现逻辑。
* **编译器与构建**: `MSVC` 编译器链集配合 `CMake`。

## 2. 物理磁盘 I/O 与调度层

必须完全脱离 Windows 的原生系统挂载逻辑，绕过内核层面对分区表的校验，直接针对硬盘上的物理扇区发起按流读取。

* **底层 API**: `Win32 API` -> 核心使用 `CreateFileW` 访问 `\\.\PhysicalDriveX`。运用 `DeviceIoControl` 下达高级指令获取底层扇区物理尺寸等参数。
* **异步并发模型 (决定产品壁垒的核心)**: **绝对不能阻断主线程**。必须采用 `IOCP (I/O Completion Ports)` 结合多线程池来执行。这能实现"磁盘 DMA 往内存塞 4KB 时，CPU 无缝将其扔进另一个线程去计算 Hash"的超级异步流水线。
  * **首选方案**：直接封装 Win32 原生 IOCP API（`CreateIoCompletionPort` + `ReadFile` + `OVERLAPPED` 结构体）。在大块顺序磁盘读取场景下，原生 API 比任何抽象层都更直观、更高效，中间少一层开销。
  * **备选方案**：如果项目后续需要跨平台扩展（如 Linux 版本），可考虑引入 `Boost.Asio`（C++）或 `Tokio`（Rust）作为统一的异步运行时抽象。但 Windows 专版优先使用原生 IOCP。

## 3. ZFS 编解码基础依赖库

ZFS 大量采用了第三方压缩算法与摘要算法压缩存放元数据和内容。不可自己造轮子，必须直接挂载最快的开源库。

* **文件流压缩与解包**:
  * **LZ4**: 引入官方库 [lz4/lz4](https://github.com/lz4/lz4)。由于其极快的处理速度，ZFS 默认使用它来压缩元数据空间。扫描读取数据后需要秒速解压。
  * **Zstandard (ZSTD)**: 引入开源库 [facebook/zstd](https://github.com/facebook/zstd)。这是现今 ZFS 数据内容块的默认高性能压缩算法。
* **哈希及校验和提取 (Checksuming)**:
  * **Fletcher2 / Fletcher4**: ZFS 原生防错校验和之一。因代码较为简短特殊，可直接从 `OpenZFS` GitHub 源码中摘取这部分 C 逻辑独立运用。
  * **SHA-256**: 特别注意！全盘地毯式扫描时会引发千亿级别的 SHA-256 判断计算。计算上限通常就是扫描速度上限。务必引入内置底层汇编级优化的 **OpenSSL 密码学库**作为校验包。
* **加密解密**:
  * **AES-256-GCM**: 现代 TrueNAS（尤其是 SCALE 版本）默认支持 ZFS Native Encryption。需集成 OpenSSL 提供的 AES-256-GCM 解密能力，在用户提供密钥/密码短语后对加密数据集进行透明解密。

## 4. ZFS 磁盘格式参考规范

开发 ZFS 解析器，光看源码是不够的，还需要权威的磁盘格式规范文档作为开发依据。

* **核心规范文档**:
  * **"ZFS On-Disk Specification"**：Sun Microsystems 原版磁盘格式规范文档（PDF），详细描述了 Uberblock、Vdev Label、Block Pointer、DNode、ZAP 等所有数据结构的二进制布局、偏移量和字段含义。这是开发的"圣经"。
* **OpenZFS 核心头文件**（必须精读）:
  * `include/sys/spa.h` — 存储池架构（SPA）定义，Uberblock 结构
  * `include/sys/dmu.h` — 数据管理单元（DMU），DNode 结构
  * `include/sys/zap_impl.h` — ZAP 微型数据库实现
  * `include/sys/vdev_raidz.h` — RAIDZ 条带映射与校验算法
  * `include/sys/zio.h` — ZFS I/O 管道，Block Pointer 结构
* **调试参考工具**:
  * `cmd/zdb/zdb.c` — OpenZFS 官方调试器源码。重点研究 `zdb -l`（读取 Vdev Labels 和 Uberblocks）和 `zdb -bb`（块指针暴力扫描）的实现逻辑，这是最权威的解析范例。

## 5. 开源参考项目

以下开源项目可作为核心算法的学习与借鉴来源：

| 项目 | 语言 | 核心借鉴点 |
|------|------|-----------|
| [baileytj3/ZFindS](https://github.com/baileytj3/ZFindS) | C | Uber Recovery（历史超级块扫描）+ Brute Recovery（暴力 DNode 雕刻），碎片重组算法的核心参考 |
| [Stefan311/ZfsSpy](https://github.com/Stefan311/ZfsSpy) | Java | Block Pointer Hunting（块指针狩猎）自动化模式，反向组装数据集目录树 |
| [exrook/zfs-rs](https://github.com/exrook/zfs-rs) | Rust | 用强类型现代语言重写的 ZFS 磁盘格式解析，结构体定义清晰易读 |
| [openzfs/zfs](https://github.com/openzfs/zfs) (cmd/zdb) | C | 官方调试器，最权威的 ZFS 底层数据结构解析实现 |

## 6. 后台扫描缓存与持久化层

在 6TB x 4 这样海量数据的暴力破解扫描中，扫描可能需要长达两昼夜。在这个过程中极有可能遭遇死机、软件暂停、或者断电关机。如果重做，用户体验为零。

* **桌面数据库引擎**: **SQLite 3**
  * 扫描算法引擎每通过哈希验证扫描到一个 `DNode`（里面包含对应文件的物理扇区位置与基本特征），就应启动本地事务异步 `INSERT` 到当前操作系统的本地 `.db` 进度文件中。
  * 用户二次启动软件，无论上次扫描断在哪，软件只需秒速读取 SQLite 缓存数据，就能瞬间展示出已恢复的文件树。它轻量、稳定且单文件储存，最适合这类恢复场景。

## 7. UI 前端显示与交互架构 (GUI)

工具软件也需要颜值，将晦涩的系统命令行包装成分层明朗的视窗将大大提升工具软件的溢价能力。我们要求引擎（算力）与前端（状态显示）应当被彻底隔离开。

* **方案 A：C# + WPF / WinUI 3 (纯血原生经典方案)**
  * 具备极其强大的多列表格、树状文件资源管理器控件生态。采用 `MVVM` 架构能让你丝滑地将 SQLite 查出的百万级文档条目展现在用户面前而不卡顿。
  * **跨界通信**: 将 C++ 引擎编译为原生本地 `.dll` 进行 C# 的 `P/Invoke` (`[DllImport]`) 挂接；或写一个 C++ / CLI 作中介过渡。
* **方案 B：Tauri + Vue 3 (全跨界新锐方案 - 推荐体验)**
  * 如果你希望界面的表现力具备类似 SaaS 互联网产品的高级感（如平滑毛玻璃过度、优雅动态折线进度图），那么前端应选择 Vue3 搭配高级前端组件库（如 Element Plus/Vuetify）。
  * 使用 `Tauri` 框架。它的优势在于将后端和前端严实包裹，但不需要像 Electron 那样吃掉 GB 级别的内存。而且如果你的底层引擎使用 Rust 开发，Tauri 可以无痛进行本地函数调用链接；若是 C++ 开发，利用 Rust 的 FFI (`libloading`) 也能相对简单地将其连接到 Web 端大屏。

## 8. 打包分发与授权封装

* **授权保护机制**: 为防止核心逆向提取，可以在 C++ 的引擎 DLL 套用 `VMProtect` 等加壳代码混淆工具。设计基于"网卡 MAC + 主板基板序列号"获取特征值的离线密钥生成鉴权算法。
* **安装打包**: 使用 `Inno Setup` 配合自定义极简界面脚本，打包出"一键安装式"的傻瓜式防呆安装程序 `setup.exe`。
