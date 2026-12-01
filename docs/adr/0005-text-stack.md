# ADR-0005: 文本栈 FreeType + HarfBuzz + SheenBidi + libunibreak，系统 API 只用于字体发现与回退

- 状态：**Proposed**（PoC-T1/T2 后转 Accepted 或修订）
- 日期：2026-12-01
- 提出：Claude

## 背景
任务书 §14 要求完整的 Unicode 文本能力（整形、双向、回退、CJK、Emoji、IME），且不能把简单 UTF-8 绘制当作国际化。

## 决策
1. 光栅化：FreeType；整形：HarfBuzz；双向：SheenBidi（Apache-2.0）；断行/字素簇/断词：libunibreak（Zlib）；规范化：utf8proc（可选）。
2. 系统字体枚举与回退列表来自平台 API（DirectWrite / fontconfig / Core Text / Android）。
3. 不默认使用 ICU（体积）。
4. COLRv1 彩色字形的实现方式由 PoC-T2 决定。

## 备选方案
| 方案 | 为何未选 |
|---|---|
| 各平台原生文本栈（DirectWrite/CoreText/…） | 跨平台排版结果不一致；Linux 无对应物；Golden 测试困难 |
| ICU 全套 | 数据 20 MB+，与体积目标冲突 |
| FriBidi | LGPL，静态链接不便 |
| stb_truetype | 无整形、无彩色字体、无提示 |

## 后果
- HarfBuzz 为 C++，启用完整文本时需要 C++ 编译器。
- FreeType FTL 要求在产品文档中署名，`lnv_third_party_notices()` 与 `lunivect pack` 自动处理。

## 验证
PoC-T1 多脚本测试集；PoC-5 体积测量。
