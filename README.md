# wakuang

Windows 上的 Monero（XMR）RandomX CPU 矿工，使用 MSYS2 UCRT64 的 C++17 工具链构建。

目标很明确：先把挖矿链路跑通（连接矿池 → 登录 → 接收任务 → 多线程计算 → 校验并提交份额），再在这个基础上做性能和易用性优化。

## 项目简介

wakuang 是一个从零实现的 Windows Monero（XMR）CPU 矿工：底层使用官方 RandomX 1.2.1，网络层自行实现 CryptoNote 的 `login → job → submit` 协议，支持 TCP/TLS、断线重连、多线程、难度包、目标校验和防刷限流。

它适合在个人 Windows 机器上学习和验证 Monero 挖矿流程，也可以直接连接 SupportXMR 等兼容 CryptoNote stratum 方言的矿池。程序不代管钱包或收益，不包含开发者抽水。

> 使用前请阅读 [DISCLAIMER.md](DISCLAIMER.md)。挖矿可能触发矿池风控、产生电费与硬件损耗，并受当地法律和矿池条款约束。

## 功能

- 内嵌官方 RandomX 1.2.1（BSD-3）x86-64 源码并直接编译进程序，启用 JIT、硬件 AES、大页内存（可用时）
- 完整数据集模式（约 2.0 GiB）与轻量模式（约 256 MiB，`--light`）
- 原生 Stratum 客户端，支持 TCP / TLS：
  - 默认使用 Monero/CryptoNote 方言：`login` → `job` → `submit`（兼容 SupportXMR、xmr-node-proxy）
  - 同时兼容 `mining.subscribe` / `mining.authorize` / `mining.submit`；矿池不支持 `login` 时自动回退
  - `mining.notify`（对象与数组两种参数格式）、`mining.set_difficulty`、`mining.set_target`、`keepalived` / `mining.keepalived`
- 多线程挖矿，默认绑定物理核心，减少线程迁移
- 挖矿期间阻止系统自动睡眠，并关闭 Windows 11 的 EcoQoS 降频
- 份额目标校验、断线重连、保活、运行统计
- 正确解析 CryptoNote 矿池的小端 `target`，避免把高难度误判成难度 1
- 任务缺少 `target` 时暂停计算，等待 `mining.set_difficulty` / `mining.set_target` 后再开始
- 防刷保护：1 秒内最多提交 5 个份额，超限自动暂停提交并丢弃，防止触发矿池风控
- CPU 占用限制（`--cpu-limit`）：按系统总占用闭环调节挖矿占空比，超过上限自动暂停，回落后恢复
- 本地模拟矿池端到端自检（`--self-test`，无需外网）
- 基准测试（`--benchmark`）与自动线程调优（`--tune`）
- 中文日志与帮助

## 环境要求

- Windows 10/11 x64
- MSYS2（UCRT64 环境），已安装：
  - `mingw-w64-ucrt-x86_64-gcc`
  - `mingw-w64-ucrt-x86_64-cmake`
  - `mingw-w64-ucrt-x86_64-ninja`
  - `mingw-w64-ucrt-x86_64-openssl`
  - `mingw-w64-ucrt-x86_64-nlohmann-json`
- 内存：完整数据集约 2.1 GiB（建议至少 4 GiB 可用）；`--light` 约 256 MiB

安装依赖示例：

```bat
C:\msys64\usr\bin\pacman.exe -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-openssl mingw-w64-ucrt-x86_64-nlohmann-json
```

## 构建

直接运行仓库根目录的 `build.bat`（双击或在 cmd 中执行）：

```bat
build.bat
```

脚本会：

1. 使用 `C:\msys64\ucrt64` 下的 GCC / CMake / Ninja 配置 `build\`
2. 以 Release 模式编译 `wakuang.exe`
3. 把运行所需的 DLL 复制到 `build\`

产物：

```
build\wakuang.exe
build\libssl-4-x64.dll
build\libcrypto-4-x64.dll
build\libgcc_s_seh-1.dll
build\libstdc++-6.dll
build\libwinpthread-1.dll
```

手动构建等价命令：

```bat
cmake -S . -B build -G Ninja ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=C:/msys64/ucrt64/bin/gcc.exe ^
  -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe ^
  -DCMAKE_MAKE_PROGRAM=C:/msys64/ucrt64/bin/ninja.exe ^
  -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64
cmake --build build -j
```

## 快速开始

先做本地自检（不需要外网）：

```bat
build\wakuang.exe --self-test
```

跑一次基准测试：

```bat
build\wakuang.exe --benchmark 15
```

自动测试不同线程数，给出建议：

```bat
build\wakuang.exe --tune 5
```

连接矿池开始挖矿。程序已内置默认钱包地址，默认 2 线程，所以最简命令是：

```bat
build\wakuang.exe -o pool.supportxmr.com:3333 --rig pc1
```

需要换钱包时用 `-u` 覆盖：

```bat
build\wakuang.exe -o pool.supportxmr.com:3333 -u 你的钱包地址 --rig pc1 -t 2
```

限制系统总 CPU 占用不超过 50%（包含其他程序）：

```bat
build\wakuang.exe -o pool.supportxmr.com:3333 --rig pc1 --cpu-limit 50
```

TLS 示例（443 端口会自动启用 TLS）：

```bat
build\wakuang.exe -o pool.supportxmr.com:443 -u 你的钱包地址 --rig pc1
```

## 参数

| 参数 | 说明 |
| --- | --- |
| `-o, --url <addr>` | 矿池地址，如 `pool.supportxmr.com:3333`；支持 `stratum+tcp://`、`stratum+tls://` 前缀和 IPv6 方括号 |
| `-u, --user <login>` | 钱包地址，可写成 `钱包.矿工名`；不填时使用内置默认地址 `44tyU6VXW9ASZgybH4GH4vQbh7M4mQELReBGneBeM2EtQfa8vSaGtssgk9soCfcp2gVyTbpcw4bDSj6PMgim7Sb88LzfT6a` |
| `-p, --pass <pass>` | 矿池密码，默认 `x` |
| `--rig <name>` | 矿工名，自动拼成 `钱包.矿工名` |
| `--tls` / `--no-tls` | 强制启用 / 禁用 TLS（默认按前缀判断，443 端口视为 TLS） |
| `-t, --threads <n>` | 挖矿线程数，默认 2，范围 1..64 |
| `--cpu-limit <n>` | 限制系统总 CPU 占用百分比（1..100，0 或 100 关闭）；按“上限 - 其他程序占用”自动调节挖矿占空比，超限暂停 |
| `--light` | 轻量模式：只分配约 256 MiB 缓存，速度明显下降，适合小内存机器 |
| `--no-huge-pages` | 禁用大页内存（默认尝试启用） |
| `--no-affinity` | 不绑定物理核心（默认绑定） |
| `--keepalive <sec>` | 空闲保活间隔，默认 60 秒，0 为关闭 |
| `--retries <n>` | 断线重连次数，0 表示无限重连 |
| `--benchmark [sec]` | 只跑基准测试，默认 10 秒 |
| `--tune [sec]` | 测试 1..逻辑线程数的算力并给出建议，默认每档 5 秒 |
| `--self-test` | 本地模拟矿池端到端自检 |
| `-v, --verbose` | 输出调试日志 |
| `-h, --help` | 显示帮助 |
| `--version` | 显示版本 |

## 本机参考性能

在 Intel i5-6200U（2 物理核心 / 4 逻辑线程，8 GiB 内存）上的实测：

| 线程数 | 算力（普通内存页） |
| --- | --- |
| 1 | 约 313 H/s |
| 2 | 约 480 H/s |
| 3 | 约 494 H/s |
| 4 | 约 548 H/s |

数据集初始化（2.0 GiB，4 线程）约 8.7 秒。开启大页内存后通常还能再提升一些，具体取决于内存和系统权限。

实际结果会受温度、功耗墙、后台程序和内存带宽影响，建议用 `--tune` 在自己的机器上实测。

## 工作原理

- 矿池下发的 `blob` 是 Monero 区块头模板：`major_version`、`minor_version`、`timestamp` 都是变长整数，之后是 32 字节 `prev_id`、4 字节 `nonce`、32 字节交易 Merkle 根。程序解析变长整数来定位 nonce，而不是写死偏移。
- 每个线程把 nonce 写入 blob，调用 `randomx_calculate_hash`，得到 32 字节小端哈希。
- 矿池下发的 32 位紧凑目标 `target` 是 **4 字节小端十六进制**。例如难度 75000 对应数值 `0x0000DFB2`，矿池会写成 `b2df0000`。程序先按小端还原数值，再换算难度；如果按大端直接解析，会得到 `0xB2DF0000`，难度被误算成 1，导致几乎每个哈希都被当成份额——这正是早期版本疯狂提交的根因。
- 32 位紧凑目标等价于 256 位目标 `target << 224`，因此只需要比较哈希的最高 64 位：`hash[24..31] < target << 32`。
- 难度与目标的关系：`target = 0xFFFFFFFF / difficulty`，`difficulty = 0xFFFFFFFF / target`。
- 连接后首先发送 `login`：`{"id":1,"method":"login","params":{"login":"钱包.矿工名","pass":"x","agent":"wakuang/0.2.0"}}`；矿池在 `result.job` 中返回首个任务，之后通过 `method:"job"` 推送新任务。
- 如果任务没有 `target`，程序不会用难度 1 兜底，而是暂存任务、停止计算，等待矿池单独下发 `mining.set_difficulty`（如 `{"method":"mining.set_difficulty","params":[75000]}`）或 `mining.set_target`，拿到有效难度后才把任务交给线程。
- 难度包支持数组、对象和直接数值三种参数形式，数值可以是数字或字符串；收到的难度会立即应用到当前任务，或应用到正在等待难度的任务。
- 找到满足目标的哈希后按方言提交：CryptoNote 为 `submit` + `{id, job_id, nonce, result}`，标准方言为 `mining.submit` + `[login, job_id, nonce_hex8, hash_hex64]`。
- 提交的 `nonce` 按 blob 中实际写入的 4 字节内存顺序转 hex（Windows x64 为小端）：例如 nonce 值 `0x12345678` 在 blob 中是 `78 56 34 12`，提交字符串必须是 `"78563412"`，不能用 `%08x` 得到 `"12345678"`。
- `result` 直接使用 `randomx_calculate_hash` 输出的 32 字节内存数据转 hex，不做字节翻转。
- 提交前有防刷限流：任意 1 秒窗口内最多提交 5 个份额，超出的份额直接丢弃并打印警告，避免因难度异常或矿池配置问题触发风控/封 IP。
- `--cpu-limit` 每 500 ms 采样一次系统总 CPU 占用和本程序占用，按“本程序可用 = 上限 - 其他程序占用”换算成挖矿占空比：其他程序占 20%、上限 50% 时，程序目标占用 30%。
- 如果系统总占用超过上限，程序立即把占空比降到 0，暂停挖矿；回落到上限以下后再按剩余空间恢复。运行统计中会显示 `CPU xx.x% (限制 50%, 占空比 xx%)`。
- 该限制只调节挖矿线程；数据集初始化会按比例减少线程，但启动阶段仍可能短暂接近满载。负载剧烈波动时实际值会围绕目标上下浮动，这是 500 ms 采样和占空比调节的正常表现。

## 大页内存

大页可以明显降低 RandomX 的 TLB 压力。程序启动时会尝试获取 `SeLockMemoryPrivilege`（锁定内存页）权限：

1. 以管理员身份运行；
2. 打开 `secpol.msc` → 本地策略 → 用户权限分配 → “锁定内存页”；
3. 把当前用户加入；
4. 重新登录后运行。

没有权限时会自动回退到普通内存页，并在日志中提示，不影响挖矿。

## 故障排查

- **连接超时 / 一直重连**：检查网络、防火墙和矿池端口；部分网络会拦截 3333 等非标准端口，可尝试 443 + TLS。
- **认证失败**：确认钱包地址完整正确；矿工名格式为 `钱包.矿工名`。
- **份额被拒绝**：可能是任务已过期（stale）或难度刚调整，少量拒绝属正常现象。
- **日志里难度只有 1、份额暴涨**：确认使用的是当前版本（已按小端解析 `target`）；若矿池只发了 `job` 而没有任何难度包，程序会显示“等待矿池下发 mining.set_difficulty”并暂停计算。不要通过提高线程数硬刷。
- **频繁提示“防刷保护触发”**：说明 1 秒内命中了超过 5 个份额，通常是难度未生效或矿池难度异常。查看前面的“矿池难度调整”日志；保护会丢弃超出部分，不会继续轰炸矿池。
- **设置 `--cpu-limit` 后经常暂停或算力很低**：说明其他程序已经接近或超过上限，本程序只能使用剩余空间；可调高上限或关闭其他占用 CPU 的程序。加 `-v` 可以看到每 500 ms 的系统/进程/其他占用采样。
- **CPU 限制仍会短时超过目标**：采样和调节周期是 500 ms，负载突变或数据集初始化阶段可能短暂过冲；稳定后应回到目标附近。
- **长时间没有提交份额**：RandomX 难度较高时属正常；若日志一直停在“等待难度包”，说明矿池没有下发 `mining.set_difficulty` / `mining.set_target`。
- **算力为 0**：确认线程数大于 0；查看是否有 VM 创建失败或内存不足的日志。
- **内存不足**：使用 `--light`，或关闭其他占用内存的程序。
- **算力偏低**：运行 `--tune` 选择最佳线程数；确认电源模式为高性能；笔记本注意散热和功耗墙。

## 已知限制

- 仅支持 Monero 的 RandomX，不适用于其他算法或币种。
- 仅 CPU 挖矿，不支持 GPU。
- TLS 目前只加密传输，不校验证书（`SSL_VERIFY_NONE`），不适合对中间人攻击敏感的场景。
- 开发环境的出站网络对多个矿池端口做了限制，真实矿池的端到端联调未完成；协议链路已通过本地模拟矿池自检覆盖。
- CPU 限制基于系统总占用，只控制本程序；其他程序占用高于上限时本程序会暂停。
- 未实现 MSR 寄存器优化、1 GiB 大页等进阶特性。
- 不包含任何开发者抽水/捐赠。

## 目录结构

```
CMakeLists.txt              构建配置
build.bat                   Windows 一键构建脚本
src/
  main.cpp                  入口、基准测试、自动调优
  app.cpp/.h                连接、Stratum 消息处理、份额提交、统计
  miner.cpp/.h              RandomX 初始化、线程、nonce、份额校验
  stratum.cpp/.h            TCP/TLS 与按行 JSON 收发
  config.cpp/.h             命令行解析与帮助
  selftest.cpp/.h           本地模拟矿池自检
  util.cpp/.h               十六进制、目标/难度、变长整数、日志等
  randomx/                  内嵌的 RandomX 1.2.1 x86-64 源码（BSD-3，含 JIT 汇编）
```

## 许可证

- `src/randomx` 使用 BSD-3-Clause 许可证，详见 `src/randomx/LICENSE`。
- 其余代码未单独声明开源许可证；如需商用或再分发，请先确认第三方组件的许可要求。

## 免责声明

本软件仅用于学习、研究和个人合法挖矿。软件按“现状”提供，不附带任何明示或暗示担保；作者不对收益、矿池封禁、硬件损坏、数据丢失、法律或税务后果承担责任。完整条款见 [DISCLAIMER.md](DISCLAIMER.md)。
