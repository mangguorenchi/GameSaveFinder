# SaveFinder 🗂️

![](https://img.shields.io/badge/Platform-Windows%2010%2F11-0078D6?style=flat-square&logo=windows)

🌐 [简体中文](./README.md) | **English**

A lightweight, portable single-EXE Windows utility for locating and managing PC game save folders. Zero installation, zero dependencies, and fully usable offline—click any detected game to jump straight to its save directory in Windows Explorer.

- [Download](#-download): Grab the standalone `SaveFinder.exe` from Releases
- [Features](#-features): Key capabilities at a glance
- [Preview](#-preview): Dark native UI screenshot
- [Usage](#-usage): Quick controls and shortcuts
- [Issues](https://github.com/mangguorenchi/GameSaveFinder/issues): Report missing games or suggestions

---

## ✨ Features

- **Single Portable EXE**: ~2.7 MB, no installation or runtime dependencies, works offline
- **Broad Detection**: Covers Steam, Epic, GOG, portable/unofficial builds, and residual saves from uninstalled games
- **One-Click Explorer Jump**: Click any game to open its save folder directly in Explorer
- **Instant Live Search**: Filter by English title, Chinese alias, or Steam AppID as you type
- **Right-Click Save Management**: Quick ZIP backup, Save-As ZIP, safe ZIP restore (auto-backs up current saves first), and Recycle Bin cleanup
- **Multi-Location Support**: Expand and open all detected save/config paths via the context menu

---

## 🖼️ Preview

![SaveFinder Preview](./docs/screenshot.png)

---

## 🚀 Usage

### 📥 Download

Download the latest `SaveFinder.exe` from the [**Releases**](https://github.com/mangguorenchi/GameSaveFinder/releases) page and double-click to run.

### 🖱️ Controls

| Action | Behavior |
| --- | --- |
| **Left Click** (or `Enter`) | Open primary save folder in Explorer (switchable to double-click under `View`) |
| **Right Click** | Open all save paths, Quick Backup, ZIP Restore, Copy Path, or Move to Recycle Bin |
| **Type / `Ctrl+F`** | Live filter by game name or Steam AppID |
| **`F5`** | Rescan |
| **`File -> Add Custom Folder`** | Add extra folders containing portable games |
| **`View`** | Filter by Legit / Unofficial / Residual saves |
