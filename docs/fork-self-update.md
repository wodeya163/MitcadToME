# 自托管更新通道（MitcadToME fork）

本仓库是上游 `mitcad/Mitcad` 的 fork。本分支把自动更新、反馈与帮助链接从上游
`mitcad/Mitcad` 指向本 fork `wodeya163/MitcadToME`，并配套了一套在本 fork 侧
签名清单、发布 Release 的工具。

## 1. 改动清单

| 文件 | 改动 |
|---|---|
| `app/update/UpdateSettings.cpp` | 更新通道地址改为本 fork：稳定通道 `<fork>/releases/latest/download/update-manifest.json`，预发布通道 `<api.github.com>/repos/<fork>/releases?per_page=20`。 |
| `app/CMakeLists.txt` | `MITCAD_ISSUE_URL`（反馈/报错）与 `MITCAD_GUIDE_URL`（帮助手册）指向本 fork。 |
| `packaging/update-key.txt` | 内置可信公钥：第一行为本 fork 自己的 Ed25519 公钥，第二行保留上游公钥作为回退信任锚。 |
| `tools/fork-release/mitcad_fork_release.py` | 清单/安装包签名、校验、续期与 GitHub Release 上传工具（Python，复刻上游 `mitcad-release` 方案）。 |
| `tools/fork-release/publish.ps1` | 一键发布封装：签名清单 → 校验 → 上传安装包与清单到本 fork Release。 |

## 2. 为什么必须重编译才能改更新源

MitCad 的更新校验在发布版里是**编译期内嵌**的，不能靠改配置文件完成：

- 更新基址与 Releases 地址在 `app/update/UpdateSettings.cpp` 中编译进二进制；
- 清单用 Ed25519 私钥签名，可信公钥编译进二进制（`packaging/update-key.txt` →
  CMake 变量 `MITCAD_UPDATE_KEY`）；
- 发布版**忽略** `MITCAD_UPDATE_URL` 等环境变量覆盖（这些只在测试构建
  `MITCAD_UPDATE_TEST_HOOKS=ON` 时生效）；
- 清单签名、下载文件的大小与 SHA-256 都要用内嵌公钥校验，不匹配即拒绝安装。

因此，要让一个安装包从“我的 GitHub”自动更新，必须：
1. 用本仓库源码重新编译出安装包（内嵌本 fork 公钥与本 fork 地址）；
2. 每次发版用对应私钥签名 `update-manifest.json` 并上传到本 fork Release。

直接拿上游官方安装包改配置，无法通过本 fork 清单的签名校验。

## 3. 密钥保管（重要）

- **私钥（32 字节种子，64 位十六进制）只保存在仓库外的安全位置**，例如
  `E:\sc_tools\mitcad-fork-release.key`。**切勿提交进仓库、不要写进命令行**。
- 仓库内 `packaging/update-key.txt` 只放**公钥**（64 位十六进制）。
- 公钥派生：`python tools/fork-release/mitcad_fork_release.py public-key --key-file <私钥文件>`。
- 轮换密钥：在 `update-key.txt` 同时保留新旧两行公钥（构建接受任一可信公钥），
  用新私钥签新版本清单；稳定一个版本后再删除旧公钥行。
- 丢失私钥将无法为本 fork 签发新的有效清单；请离线备份私钥。

## 4. 构建环境要求（出包前必备）

上游在隔离 VM 内构建，本机按 `docs/development.md` 与 `tools/dev-env/setup-windows.ps1`
准备工具链。Windows 发布版至少需要：

- Visual Studio 2022 或更新（C++ 桌面开发工具集，MSVC）；
- Qt 6.12 **MSVC 64 位**套件（注意：MinGW 套件与 MSVC 产物 ABI 不兼容）；
- vcpkg，并按 `third_party/vcpkg-ports` 构建 Open CASCADE Technology 8.0.1（含补丁）、OpenSSL；
- 与 `rust-toolchain.toml` 对齐的 Rust 工具链；
- Cycles 渲染器与 Open Image Denoise（按 `docs/rendering.md` 构建）；
- CMake 3.25+、Ninja、NSIS 3.10。

> 本 fork 仓库只承载源码与发布工具；真正的安装包在满足上述条件的构建环境中产出。

## 5. 发布流程

### 不可覆盖的增量版本规则

已发布的 tag、清单和安装资产都是不可变的。修复和优化不得复用旧版本号，也不得
删除后重传同名资产来改写历史；每次发布都把 `CMakeLists.txt` 的版本号至少增加一个
补丁版本，再使用该版本创建新的 Release。新版本稳定后可以下线更早的 Release，只保留
最新的一个版本，但不得改动新版本已经发布的资产。

`publish.ps1` 在签名或上传前检查源码版本和远程 tag：版本不一致、tag 已存在或
同名资产已存在时直接停止，要求先递增版本。第一次从 `1.0.0` 更新到 `1.0.1` 后，
此规则同样适用于之后的补丁更新。

1. 在构建环境中按上游流程编译出 Windows 离线 NSIS 安装包
   （`mitcad-<version>-windows-x64-offline.exe`）。
2. 生成该版本专属的 30 MiB 分片、完整校验值和断点续传引导器：

   ```powershell
   .\tools\fork-release\make-windows-bootstrap.ps1 `
       -Version 1.0.1 `
       -Installer D:\build\mitcad-1.0.1-windows-x64-offline.exe
   ```

3. 确认私钥文件就位，使用上一步的 `PartsDir` 一键签名并发布：

   ```powershell
   .\tools\fork-release\publish.ps1 -Version 1.0.1 `
       -Installer D:\build\release-parts\mitcad-1.0.1-windows-x64.exe `
       -PartsDir D:\build\release-parts
   ```

   脚本会：
   - 用私钥签名 `update-manifest.json`（含安装包大小、SHA-256、下载地址）；
   - 用内嵌公钥回读校验清单与安装包；
   - 在本 fork 新建 draft Release，上传清单、引导器和分片，全部成功后才发布为
     latest；已有 tag、Release 或同名资产时拒绝执行。
4. 已安装的本 fork 构建启动后，每天检查一次
   `https://github.com/wodeya163/MitcadToME/releases/latest/download/update-manifest.json`，
   校验通过后提示安装更新。

### 手动签名/校验（等价命令）

```powershell
# 生成清单（在构建环境、私钥就位时）
python tools/fork-release/mitcad_fork_release.py manifest `
  --version 0.86.0 `
  --notes  https://github.com/wodeya163/MitcadToME/releases/tag/v0.86.0 `
  --asset  windows-x64  mitcad-0.86.0-windows-x64.exe `
           https://github.com/wodeya163/MitcadToME/releases/download/v0.86.0/mitcad-0.86.0-windows-x64.exe `
  --out update-manifest.json

# 校验清单与安装包
python tools/fork-release/mitcad_fork_release.py verify `
  --manifest update-manifest.json --key <update-key.txt 中的公钥> `
  --asset windows-x64 mitcad-0.86.0-windows-x64.exe

# 上传到 Release
python tools/fork-release/mitcad_fork_release.py upload `
  --repo wodeya163/MitcadToME --tag v0.86.0 --manifest update-manifest.json `
  --asset mitcad-0.86.0-windows-x64.exe
```

## 6. 简体中文

上游已内置完整简体中文翻译（`app/translations/mitcad_zh_CN.ts`、
`model_zh_CN.ts`，18947 条、0 未完成），无需再从源码新做中文语言包。
安装后在 **Tools › Preferences › Language（工具 › 偏好设置 › 语言）** 选择
**简体中文**即可。若需要把默认界面语言固定为中文，在构建时按
`framework/UserGuide.hpp`/语言加载处的默认语言设置点调整（见上游
`docs/translations.md`）。

## 7. 清单格式与有效期

清单结构、字段、90 天有效期（+14 天时钟容差）、文件与浏览器包签名规则，
与上游 `docs/updates.md` 一致；本工具 `sign_file` / `sign_manifest` 按同一字节
方案签名，校验端可直接识别。
