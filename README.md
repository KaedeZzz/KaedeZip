# KaedeZip

轻量级跨平台 C++ 桌面 ZIP 压缩软件（Qt 6 Widgets + libzip），参考 7-Zip 的简洁交互设计，支持 Windows / Linux / macOS。

## 已实现功能
- **浏览压缩包**：虚拟目录树导航（双击进入子目录 / `..` 返回上级）、按列排序、当前目录实时筛选
- **创建与编辑**：新建 ZIP、向已有 ZIP 的当前目录添加文件或整个文件夹、原地删除包内条目
- **解压**：支持全部解压或仅解压选中文件/文件夹，内置 Zip-Slip 路径穿越安全防护
- **加密与校验**：支持 AES-256 加密/解密、压缩级别选择（0/1/6/9）、一键 CRC32 完整性测试
- **交互体验**：支持拖拽 `.zip` 直接打开、拖拽文件直接压缩/添加、后台多线程不卡界面、实时进度条与取消操作、命令行参数打开 `.zip`

---

## 编译指南

### 1. Windows（推荐 MSVC + vcpkg + Qt 6）
```powershell
# 1) 使用 vcpkg 安装 libzip
vcpkg install libzip:x64-windows

# 2) 配置并编译（将路径替换为你的 Qt6 和 vcpkg 实际路径）
cmake -B build -G Ninja ^
  -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake ^
  -DCMAKE_PREFIX_PATH=C:/Qt/6.7.0/msvc2019_64
cmake --build build --config Release

# 3) 打包 Qt 运行时 DLL（方便双击直接运行）
C:/Qt/6.7.0/msvc2019_64/bin/windeployqt.exe build/KaedeZip.exe
```

### 2. macOS（Homebrew）
```bash
brew install qt@6 libzip cmake ninja
cmake -B build -G Ninja -DCMAKE_PREFIX_PATH="$(brew --prefix qt@6)"
cmake --build build
open build/KaedeZip.app
```

### 3. Linux（Ubuntu / Debian）
```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build pkg-config qt6-base-dev libzip-dev
cmake -B build -G Ninja
cmake --build build
./build/KaedeZip
```

## 运行单元测试
```bash
ctest --test-dir build --output-on-failure
```
