# ADR-0008: Media 默认使用平台媒体框架；FFmpeg 为可选、仅动态链接的后端

- 状态：**Proposed**（Phase 5 前由负责人与法律审查确认）
- 日期：2026-12-01
- 提出：Claude

## 背景
任务书 §19、§24 要求评估 FFmpeg 与平台接口，特别审查专利与许可证。FFmpeg 官方 LGPL 合规清单建议动态链接并提供对应源码；H.264/HEVC/AAC 等格式涉及专利池。

## 决策
1. 默认后端：Media Foundation（Windows）、AVFoundation/VideoToolbox（Apple）、MediaCodec（Android）。
2. FFmpeg 后端可选，仅支持动态链接到应用开发者提供的 LGPL 构建；`lunivect pack` 检查合规。
3. Linux 媒体后端（FFmpeg 或 GStreamer）在 PoC-9 后决定。
4. Media 是可选模块，不启用时不链接任何媒体框架。

## 后果
- 不同平台支持的格式集合不同，通过能力查询暴露。
- 单文件发布与 FFmpeg 后端不兼容（需求审查 R-10）。

## 验证
PoC-9；发布前法律审查。**本 ADR 不构成法律意见。**
