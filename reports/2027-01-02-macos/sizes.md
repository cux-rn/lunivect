## macOS shared library, by module

- Date: `2027-01-01` | Commit: `89c8c7ca70d7` | Report-only (`T5-PERF-04`)

| Config | File size | Stripped | `.text` | `.rodata`/`.rdata` | `.data` | `.bss` | `other` | Fill |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `minimal-window` | **1.34 MiB** (1,407,456 B) | **1.18 MiB** (1,234,024 B) | 867.3 KiB | 172.2 KiB | 34.4 KiB | 6.4 KiB | 0.0 KiB | 0.3 KiB |
| `typical-ui` | **6.92 MiB** (7,251,840 B) | **6.25 MiB** (6,553,000 B) | 4632.4 KiB | 1488.0 KiB | 39.3 KiB | 7.2 KiB | 0.0 KiB | 0.7 KiB |
| `full-features` | **8.96 MiB** (9,390,624 B) | **8.18 MiB** (8,580,360 B) | 6139.6 KiB | 1911.8 KiB | 40.5 KiB | 152.4 KiB | 0.0 KiB | 1.0 KiB |

| Module (`.text`+`.rodata`/`.rdata`) | `minimal-window` | `typical-ui` | `full-features` |
| --- | ---: | ---: | ---: |
| SDL3 | 318.8 KiB | 318.6 KiB | 318.6 KiB |
| GPU: RHI Core | 104.3 KiB | 104.3 KiB | 104.3 KiB |
| Lunivect::Platform | 237.9 KiB | 238.9 KiB | 238.9 KiB |
| Lunivect::Core | 227.6 KiB | 227.6 KiB | 227.6 KiB |
| Merged Strings / Constants Pool | 105.5 KiB | 216.5 KiB | 245.1 KiB |
| Unwind / Exception Tables | 7.4 KiB | 25.5 KiB | 32.9 KiB |
| CRT / OS / Linker | 37.8 KiB | 40.3 KiB | 41.6 KiB |
| HarfBuzz | 0.0 KiB | 816.3 KiB | 816.3 KiB |
| FreeType | 0.0 KiB | 454.5 KiB | 454.5 KiB |
| SheenBidi | 0.0 KiB | 73.1 KiB | 73.1 KiB |
| libunibreak | 0.0 KiB | 131.5 KiB | 131.5 KiB |
| Built-in Shaders | 0.0 KiB | 611.3 KiB | 737.0 KiB |
| Lunivect::UI | 0.0 KiB | 1393.9 KiB | 1394.4 KiB |
| Lunivect::Inspect | 0.0 KiB | 11.3 KiB | 11.3 KiB |
| Lunivect::Layout | 0.0 KiB | 340.3 KiB | 340.2 KiB |
| Lunivect::Render2D (excl. shaders) | 0.0 KiB | 306.8 KiB | 306.8 KiB |
| Lunivect::Text | 0.0 KiB | 124.2 KiB | 124.2 KiB |
| Lunivect::Image | 0.0 KiB | 541.7 KiB | 541.7 KiB |
| Lunivect::Animation | 0.0 KiB | 47.2 KiB | 47.2 KiB |
| Lunivect::App | 0.0 KiB | 95.8 KiB | 95.8 KiB |
| Image / Media / Audio 3P | 0.0 KiB | 0.0 KiB | 1201.7 KiB |
| Lunivect::Render3D | 0.0 KiB | 0.0 KiB | 61.6 KiB |
| Lunivect::Scene3D | 0.0 KiB | 0.0 KiB | 25.7 KiB |
| Lunivect::ModelImport | 0.0 KiB | 0.0 KiB | 118.8 KiB |
| Lunivect::Ext::Viewport3D | 0.0 KiB | 0.0 KiB | 14.6 KiB |
| Lunivect::Game2D | 0.0 KiB | 0.0 KiB | 43.6 KiB |
| Lunivect::Media | 0.0 KiB | 0.0 KiB | 164.8 KiB |
| Lunivect::Audio | 0.0 KiB | 0.0 KiB | 136.8 KiB |
