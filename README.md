# SaveFinder 🗂️

![](https://img.shields.io/badge/Platform-Windows%2010%2F11-0078D6?style=flat-square&logo=windows)

🌐 **简体中文** | [English](./README_EN.md)

这是一个轻量化、开箱即用的 Windows 游戏存档查找与管理工具。**仅需单个 `.exe` 文件即可离线运行**，打开即可快速扫描电脑上的正版、学习版游戏以及已卸载游戏的残留存档，点击游戏直接弹出文件管理器跳转到存档目录。

- [下载软件](#-下载软件)：前往 Releases 获取单文件 `SaveFinder.exe`
- [问题反馈](https://github.com/mangguorenchi/GameSaveFinder/issues)：欢迎提交漏检游戏或建议

---

## ✨ 特性列表

- **单文件便携**：约 2.7 MB，零安装、零依赖，离线可用
- **全来源识别**：自动区分正版平台（Steam / Epic / GOG）、学习版及已卸载的残留存档
- **点击直达存档**：左键点击直接打开资源管理器跳到存档所在目录
- **中英文即时搜索**：支持按英文名、常见中文名与 Steam AppID 快速过滤
- **右键存档管理**：支持一键快速备份、另存为 ZIP、从 ZIP 安全还原（还原前自动保护备份）以及移入回收站清理残留存档
- **多路径支持**：同一游戏存在多处存档或配置目录时，右键可逐一打开

---

## 🖼️ 界面预览

![SaveFinder Preview](./docs/screenshot.png)

---

## 🚀 用户使用指南

### 📥 下载软件

前往 [**Releases 页面**](https://github.com/mangguorenchi/GameSaveFinder/releases) 下载最新的 `SaveFinder.exe`，放在任意位置双击即可运行。

### 🖱️ 常用操作

| 操作 | 效果 |
| --- | --- |
| **左键单击**（或 `Enter`） | 直接打开资源管理器跳转到主存档位置（可在 `查看(V)` 中切换为双击打开） |
| **右键点击游戏** | 查看全部多处存档路径、快速备份、ZIP 还原、复制路径、移入回收站清理 |
| **直接打字 / `Ctrl+F`** | 即时搜索（支持中文名、英文名、Steam AppID） |
| **`F5`** | 重新扫描 |
| **`文件(F) -> 添加自定义游戏目录`** | 手动添加额外存放绿色版/学习版游戏的文件夹 |
| **`查看(V)`** | 按「正版 / 学习版 / 残留存档」筛选 |
