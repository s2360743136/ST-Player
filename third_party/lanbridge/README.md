# LanBridge · 内嵌跨平台局域网互通引擎

`third_party/lanbridge` 是为 ST-Player 编写的纯 Rust 双端对等局域网互通核心库，以 C ABI 静态库（`lanbridge-ffi`）直接链接进 ST-Player 单进程（同时也保留了独立的命令行/Web 控制台 Crate `lanbridge-app` 供单独调试）。

## Workspace 结构

- `crates/lanbridge-proto`：线缆协议定义（ChaCha20-Poly1305 AEAD 帧封装、键鼠事件、剪贴板载荷、屏幕流帧与控制指令、带主动探测标记的 UDP 发现信标 `DiscoveryBeacon`）。
- `crates/lanbridge-platform`：Windows（`WH_MOUSE_LL`/`WH_KEYBOARD_LL` + Raw Input 推边累计 + `SendInput` + Win32 剪贴板）与 macOS（`CGEventTap` + `CGEventPost` + `NSPasteboard`）原生输入/剪贴板后端。
- `crates/lanbridge-core`：核心连接状态机、1.6 秒心跳超时防死锁释放、多网卡枚举与定向 UDP 发现/子网过滤/主动回包、双向剪贴板同步与防积压视频帧队列。
- `crates/lanbridge-ffi`：供 ST-Player C++/Qt6 静态链接的 C ABI 封装（头文件位于 `crates/lanbridge-ffi/include/lanbridge_ffi.h`）。
- `crates/lanbridge-app`：可选独立运行入口与本地 Web 控制台（仅监听 `127.0.0.1:24880`）。

## 运行单元测试

```bash
cargo test --manifest-path third_party/lanbridge/Cargo.toml -p lanbridge-core -p lanbridge-proto -p lanbridge-ffi
```

## 独立调试运行（可选）

```bash
cargo build --release --manifest-path third_party/lanbridge/Cargo.toml -p lanbridge-app
```

> 正式随 ST-Player 构建时，只需在 CMake 配置保持 `-DMP_ENABLE_LAN_BRIDGE=ON`（默认开启），CMake 会自动调用 Cargo 构建 `lanbridge-ffi` 静态库并链接进主程序。详见 [docs/lan-bridge.md](../../docs/lan-bridge.md)。
