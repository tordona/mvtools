# MVTools Multi-Platform Benchmark Summary

**Generated:** 2026-12-17 16:35:29  
**Benchmark Suite:** MvToolsBenchmarks-Compare.ps1 (v2.6.0)  
**Reference Target:** 1080p 24 fps -> 60 fps Interpolation  
**Platforms Evaluated:** Snapdragon-C, Snapdragon-7cGen2, Snapdragon-8cxGen1, Snapdragon-850, Snapdragon-8cxGen3, Snapdragon-8cxGen2, Snapdragon-X-Plus, Intel-N100, Core-i5-8259U, Core-i7-11850H, RyzenAI-5-340, Core-i5-1135G7, Core-i3-1215U, Core-i5-7Y54, Generic-x64  

## Cross-Platform Recommended Daily Driver Matrix (Balanced Tier)

| Platform | Engine | Avg FPS | 1% Low FPS | CPU Load (Avg/Peak) | GPU Load (Avg/Peak) | Dropped Frames | Dedicated Matrix |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **Snapdragon C (8x Kryo, Adreno A643) *(Memory-Constrained)*** | CPU NEON | **59.99** | **39.38** | 12.8% / 19.0% | 35.1% / 36.3% | 125 frames *(VSync)* | [Snapdragon-C Matrix](BenchmarkMatrix_Comparison_Snapdragon-C.md) |
| **Snapdragon 7c Gen 2 (Kryo 468, Adreno 618) *(Memory-Constrained)*** | CPU NEON | **60.00** | **53.97** | 11.6% / 12.7% | 51.4% / 52.1% | 0 frames | [Snapdragon-7cGen2 Matrix](BenchmarkMatrix_Comparison_Snapdragon-7cGen2.md) |
| **Snapdragon 8cx Gen 1 / SQ1 (Kryo 495, Adreno 675)** | CPU NEON | **60.00** | **53.97** | 11.2% / 12.0% | 24.0% / 25.9% | 0 frames | [Snapdragon-8cxGen1 Matrix](BenchmarkMatrix_Comparison_Snapdragon-8cxGen1.md) |
| **Snapdragon 8cx Gen 1 / SQ1 (Kryo 495, Adreno 675)** | D3D12 GPU | **60.00** | **55.03** | 8.7% / 9.8% | 53.6% / 62.7% | 0 frames | [Snapdragon-8cxGen1 Matrix](BenchmarkMatrix_Comparison_Snapdragon-8cxGen1.md) |
| **Snapdragon 850 (Kryo 385, Adreno 630)** | CPU NEON | **60.00** | **54.25** | 14.3% / 15.9% | 53.5% / 54.8% | 49 frames | [Snapdragon-850 Matrix](BenchmarkMatrix_Comparison_Snapdragon-850.md) |
| **Snapdragon 8cx Gen 3 (Kryo Cortex-X1/A78, Adreno 690)** | CPU NEON | **60.00** | **54.42** | 5.9% / 6.5% | 12.6% / 13.7% | 3 frames | [Snapdragon-8cxGen3 Matrix](BenchmarkMatrix_Comparison_Snapdragon-8cxGen3.md) |
| **Snapdragon 8cx Gen 3 (Kryo Cortex-X1/A78, Adreno 690)** | D3D12 GPU | **60.00** | **54.36** | 4.5% / 5.2% | 49.6% / 51.1% | 3 frames | [Snapdragon-8cxGen3 Matrix](BenchmarkMatrix_Comparison_Snapdragon-8cxGen3.md) |
| **Snapdragon 8cx Gen 2 / SQ2 (Kryo 495, Adreno 680)** | CPU NEON | **60.00** | **53.28** | 10.7% / 16.8% | 23.8% / 25.3% | 2 frames | [Snapdragon-8cxGen2 Matrix](BenchmarkMatrix_Comparison_Snapdragon-8cxGen2.md) |
| **Snapdragon 8cx Gen 2 / SQ2 (Kryo 495, Adreno 680)** | D3D12 GPU | **60.00** | **53.18** | 8.2% / 10.5% | 60.9% / 65.4% | 1 frames | [Snapdragon-8cxGen2 Matrix](BenchmarkMatrix_Comparison_Snapdragon-8cxGen2.md) |
| **Snapdragon X Plus (Qualcomm Oryon CPU, Adreno X1 GPU)** | CPU NEON | **60.01** | **53.18** | 6.9% / 8.1% | 25.2% / 25.9% | 261 frames | [Snapdragon-X-Plus Matrix](BenchmarkMatrix_Comparison_Snapdragon-X-Plus.md) |
| **Snapdragon X Plus (Qualcomm Oryon CPU, Adreno X1 GPU)** | D3D12 GPU | **60.00** | **55.53** | 6.3% / 7.3% | 63.8% / 70.2% | 0 frames | [Snapdragon-X-Plus Matrix](BenchmarkMatrix_Comparison_Snapdragon-X-Plus.md) |
| **Intel Processor N100 (4C/4T Gracemont @ 6 W TDP, Intel UHD Graphics 24EU)** | CPU SIMD | **60.01** | **54.90** | 41.5% / 45.5% | 38.5% / 40.0% | 0 frames | [Intel-N100 Matrix](BenchmarkMatrix_Comparison_Intel-N100.md) |
| **Intel Processor N100 (4C/4T Gracemont @ 6 W TDP, Intel UHD Graphics 24EU)** | D3D12 GPU | **60.00** | **53.28** | 48.2% / 256.6% | 75.4% / 76.9% | 0 frames | [Intel-N100 Matrix](BenchmarkMatrix_Comparison_Intel-N100.md) |
| **Intel Core i5-8259U (4C/8T Coffee Lake-U @ 28 W TDP, Intel Iris Plus Graphics 655)** | CPU SIMD | **60.00** | **54.72** | 15.1% / 25.7% | 23.6% / 24.7% | 0 frames | [Core-i5-8259U Matrix](BenchmarkMatrix_Comparison_Core-i5-8259U.md) |
| **Intel Core i7-11850H (8C/16T Tiger Lake-H @ 45 W TDP, Intel UHD Graphics 32EU)** | CPU SIMD | **60.00** | **54.68** | 4.5% / 4.8% | 22.7% / 23.1% | 0 frames | [Core-i7-11850H Matrix](BenchmarkMatrix_Comparison_Core-i7-11850H.md) |
| **AMD Ryzen AI 5 340 (3x Zen 5 + 3x Zen 5c Cores, Radeon 840M RDNA 3.5 @ 2.9 GHz)** | CPU SIMD | **59.90** | **52.23** | 10.7% / 13.2% | 40.8% / 41.3% | 0 frames | [RyzenAI-5-340 Matrix](BenchmarkMatrix_Comparison_RyzenAI-5-340.md) |
| **Intel Core i5-1135G7 (4C/8T Tiger Lake-U @ 12 W TDP, Intel Iris Xe Graphics 80EU)** | CPU SIMD | **60.00** | **54.22** | 6.2% / 6.4% | 22.9% / 23.7% | 0 frames | [Core-i5-1135G7 Matrix](BenchmarkMatrix_Comparison_Core-i5-1135G7.md) |
| **Intel Core i3-1215U (2P+4E/8T Alder Lake-U @ 15 W TDP, Intel UHD Graphics 64EU)** | CPU SIMD | **60.00** | **55.13** | 20.8% / 22.4% | 55.1% / 56.1% | 0 frames | [Core-i3-1215U Matrix](BenchmarkMatrix_Comparison_Core-i3-1215U.md) |
| **Generic x86-64 (Intel(R) Core(TM) i5-7Y54 CPU @ 1.20GHz, Intel(R) HD Graphics 615)** | CPU SIMD | **60.00** | **55.09** | 24.4% / 26.5% | 46.2% / 47.1% | 0 frames | [Core-i5-7Y54 Matrix](BenchmarkMatrix_Comparison_Core-i5-7Y54.md) |
| **Generic x86-64 (Intel(R) Pentium(R) Silver N5030 CPU @ 1.10GHz, Intel(R) UHD Graphics 605)** | CPU SIMD | **59.97** | **54.50** | 59.2% / 65.2% | 100.5% / 113.3% | 31 frames | [Generic-x64 Matrix](BenchmarkMatrix_Comparison_Generic-x64.md) |

---

## Dedicated Platform Comparison Matrices

- **[Snapdragon C (8x Kryo, Adreno A643)](BenchmarkMatrix_Comparison_Snapdragon-C.md)** (Identifier: `Snapdragon-C`): Eco, Balanced, MaxQuality tiers tested
- **[Snapdragon 7c Gen 2 (Kryo 468, Adreno 618)](BenchmarkMatrix_Comparison_Snapdragon-7cGen2.md)** (Identifier: `Snapdragon-7cGen2`): Eco, Balanced, MaxQuality tiers tested
- **[Snapdragon 8cx Gen 1 / SQ1 (Kryo 495, Adreno 675)](BenchmarkMatrix_Comparison_Snapdragon-8cxGen1.md)** (Identifier: `Snapdragon-8cxGen1`): Eco, Balanced, MaxQuality tiers tested
- **[Snapdragon 850 (Kryo 385, Adreno 630)](BenchmarkMatrix_Comparison_Snapdragon-850.md)** (Identifier: `Snapdragon-850`): Eco, Balanced, MaxQuality tiers tested
- **[Snapdragon 8cx Gen 3 (Kryo Cortex-X1/A78, Adreno 690)](BenchmarkMatrix_Comparison_Snapdragon-8cxGen3.md)** (Identifier: `Snapdragon-8cxGen3`): Eco, Balanced, MaxQuality tiers tested
- **[Snapdragon 8cx Gen 2 / SQ2 (Kryo 495, Adreno 680)](BenchmarkMatrix_Comparison_Snapdragon-8cxGen2.md)** (Identifier: `Snapdragon-8cxGen2`): Eco, Balanced, MaxQuality tiers tested
- **[Snapdragon X Plus (Qualcomm Oryon CPU, Adreno X1 GPU)](BenchmarkMatrix_Comparison_Snapdragon-X-Plus.md)** (Identifier: `Snapdragon-X-Plus`): Eco, Balanced, MaxQuality tiers tested
- **[Intel Processor N100 (4C/4T Gracemont @ 6 W TDP, Intel UHD Graphics 24EU)](BenchmarkMatrix_Comparison_Intel-N100.md)** (Identifier: `Intel-N100`): Eco, Balanced, MaxQuality tiers tested
- **[Intel Core i5-8259U (4C/8T Coffee Lake-U @ 28 W TDP, Intel Iris Plus Graphics 655)](BenchmarkMatrix_Comparison_Core-i5-8259U.md)** (Identifier: `Core-i5-8259U`): Eco, Balanced, MaxQuality tiers tested
- **[Intel Core i7-11850H (8C/16T Tiger Lake-H @ 45 W TDP, Intel UHD Graphics 32EU)](BenchmarkMatrix_Comparison_Core-i7-11850H.md)** (Identifier: `Core-i7-11850H`): Eco, Balanced, MaxQuality tiers tested
- **[AMD Ryzen AI 5 340 (3x Zen 5 + 3x Zen 5c Cores, Radeon 840M RDNA 3.5 @ 2.9 GHz)](BenchmarkMatrix_Comparison_RyzenAI-5-340.md)** (Identifier: `RyzenAI-5-340`): Eco, Balanced, MaxQuality tiers tested
- **[Intel Core i5-1135G7 (4C/8T Tiger Lake-U @ 12 W TDP, Intel Iris Xe Graphics 80EU)](BenchmarkMatrix_Comparison_Core-i5-1135G7.md)** (Identifier: `Core-i5-1135G7`): Eco, Balanced, MaxQuality tiers tested
- **[Intel Core i3-1215U (2P+4E/8T Alder Lake-U @ 15 W TDP, Intel UHD Graphics 64EU)](BenchmarkMatrix_Comparison_Core-i3-1215U.md)** (Identifier: `Core-i3-1215U`): Eco, Balanced, MaxQuality tiers tested
- **[Generic x86-64 (Intel(R) Core(TM) i5-7Y54 CPU @ 1.20GHz, Intel(R) HD Graphics 615)](BenchmarkMatrix_Comparison_Core-i5-7Y54.md)** (Identifier: `Core-i5-7Y54`): Eco, Balanced, MaxQuality tiers tested
- **[Generic x86-64 (Intel(R) Pentium(R) Silver N5030 CPU @ 1.10GHz, Intel(R) UHD Graphics 605)](BenchmarkMatrix_Comparison_Generic-x64.md)** (Identifier: `Generic-x64`): Eco, Balanced, MaxQuality tiers tested

