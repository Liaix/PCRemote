# PCRemote

PCRemote 是一个基于 Windows C++/MFC 的远程协助工程，包含管理端、服务端生成器、远程桌面、后台屏幕、文件管理、终端、进程、注册表、服务、窗口、音频和视频等模块。

## 工程结构

- `PCRemote/`：管理端界面与功能实现
- `Server/`：服务端、宿主与生成器
- `shared/`：管理端与服务端共享协议/配置
- `高速屏幕/`：高速屏幕相关实现
- `后台屏幕/`：后台屏幕相关实现
- `balloonui-main/`：界面组件依赖
- `tests/`：PowerShell E2E 和 UI smoke tests
- `scripts/`：构建与辅助脚本

## 构建

使用 Visual Studio 2022 的 Developer PowerShell：

```powershell
MSBuild .\PCRemote.sln /m /t:Rebuild /p:Configuration=Release /p:Platform=Win32
```

构建输出位于 `Release/`。该目录属于本机构建产物，不纳入 Git。

## 服务端生成

在管理端选择“生成服务端”，生成结果位于：

```text
Release\GeneratedServer\server\server.exe
```

当前 EXE 生成器会保持兼容的 `328,972 bytes` 最终尺寸，资源管理器大小列显示为 `322 KB`。

## 测试

```powershell
pwsh .\tests\ServerBuilderE2E.ps1
```

## 使用说明

本项目仅用于获得明确授权的远程协助、软件调试、实验室研究和教学环境。部署前请自行配置访问控制、身份认证、日志审计与网络边界。

## License

[MIT](LICENSE)

