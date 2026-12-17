# MVTools Benchmark Comparison Matrix - Snapdragon-C

**Host Platform:** Qualcomm Snapdragon C (8x Kryo: 1 Prime @ 3.0 GHz + 3 Perf @ 2.6 GHz + 4 Eff @ 2.0 GHz)  
**Platform Identifier:** Snapdragon-C  
**Memory Environment:** Memory-Constrained Hardware (<= 4 GB RAM or low physical memory headroom)  
**PotPlayer Version:** 1.7.23171 (Build: 2026-10-30 02:23:32)  
**Benchmark Suite:** MvToolsBenchmark-Start.ps1 (v2.6.5) — 165 s Sustained Capture (Post-15 s Warmup)  
**Generated:** 2026-12-17 16:35:29  
**Reference Target:** tears_of_steel_1080p.mov  

| Tier | Motion Engine | Avg FPS | 1% Low FPS | 0.1% Low FPS | CPU Load (Avg/Peak) | GPU Load (Avg/Peak) | PotPlayer GPU | RAM Working Set | Dropped Frames |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| **Eco** | CPU NEON | **59.99** | **53.13** | 32.75 | 10.6% / 23.4% | 35.0% / 36.3% | 30.6% | 283.1 MB | 67 frames *(VSync)* |
| **Eco** | D3D12 GPU *(Preview)* | **60.00** | **42.21** | 34.31 | 8.0% / 12.8% | 87.1% / 95.1% | 84.6% | 357.9 MB | 355 frames *(VSync)* |
| **Balanced** | CPU NEON | **59.99** | **39.38** | 32.63 | 12.8% / 19.0% | 35.1% / 36.3% | 30.6% | 295.5 MB | 125 frames *(VSync)* |
| **Balanced** | D3D12 GPU *(Preview)* | **51.74** | **20.62** | 0.99 | 8.5% / 15.0% | 120.2% / 128.5% | 118.7% | 362.3 MB | 1,236 frames |
| **MaxQuality** | CPU NEON | **59.99** | **40.54** | 32.53 | 13.2% / 21.5% | 35.1% / 36.2% | 30.6% | 308.8 MB | 139 frames *(VSync)* |
| **MaxQuality** | D3D12 GPU *(Preview)* | **51.10** | **19.93** | 0.99 | 8.5% / 15.0% | 120.3% / 126.0% | 118.9% | 365.7 MB | 1,213 frames |

> [!NOTE]
> **Engine Status:** ARM64 CPU NEON (`mvtools2.dll`) is the sole supported production engine for Snapdragon C. Experimental Direct3D 12 GPU offload (`MEnableD3D12(true)`) saturated the Adreno A643 iGPU at **87.1% avg (95.1% peak)** on Eco and **120.2%–120.3% avg (128.5% peak)** on Balanced/MaxQuality, collapsing 1% low to `19.93–20.62 fps` and `0.1%` low to `0.99 fps`.

> [!NOTE]
> **4K Empirical Validation (`tearsofsteel_4k.mov`, Eco 20 s):** 4K interpolation stalled at **25.20 fps** (`0.99 fps` 1% low, `3,161.2/s` pagefile swapping, `314 MB` min free RAM) on CPU NEON and **15.15 fps** (`0.98 fps` 1% low, `124.2%` GPU, `4,976.6/s` pagefile swapping, `111 MB` min free RAM) on D3D12 GPU. All Snapdragon C profiles bypass 4K (`src.Width() > 2048`) to preserve native 4K playback.

### Key Architectural Findings & Trade-Offs

1. **Eco Tier (Battery & Sustained Pacing Priority):**
   - **Frame Rate & Pacing:** Sustained **59.99 fps** (1% Low: **53.13 fps**, Dropped: 67 frames due to 59.60 Hz panel VSync phase drift).
   - **Compute Load:** System CPU averaged 10.6% (Peak: 23.4%) on native ARM64 NEON with working set of 283.1 MB.

2. **Balanced Tier (Recommended Daily Driver):**
   - **Frame Rate & Pacing:** Sustained **59.99 fps** (1% Low: **39.38 fps**, Dropped: 125 frames due to 59.25 Hz panel VSync phase drift).
   - **Compute Load:** System CPU averaged 12.8% (Peak: 19.0%) on native ARM64 NEON with working set of 295.5 MB.

3. **MaxQuality Tier (High-Fidelity Action & Detail):**
   - **Frame Rate & Pacing:** Sustained **59.99 fps** (1% Low: **40.54 fps**, Dropped: 139 frames due to 59.16 Hz panel VSync phase drift).
   - **Compute Load:** System CPU averaged 13.2% (Peak: 21.5%) on native ARM64 NEON with working set of 308.8 MB.

### Platform Assessment & Profile Recommendation

- **Stability & Real-Time Headroom:** All evaluated CPU NEON tiers sustained real-time 59.99 fps over 165 s on **Qualcomm Snapdragon C (8x Kryo: 1 Prime @ 3.0 GHz + 3 Perf @ 2.6 GHz + 4 Eff @ 2.0 GHz)**. **Eco** delivered the highest 1% low consistency (`53.13 fps`) and lowest CPU/RAM footprint (`10.6%` / `283.1 MB`).
- **Memory-Constrained Hardware Headroom:** Benchmarks on this platform were executed on a 4 GB memory-constrained device (`3,818 MB` total RAM). To minimize Windows working-set compression and secondary SSD pagefile swapping, **Eco** (or **Balanced**) on CPU NEON is recommended.
- **Display Hardware Refresh Rate Impact:** Telemetry indicates this platform's physical panel scanned between **59.16 Hz** and **59.60 Hz** during the 165 s CPU NEON runs, causing periodic DXGI Flip Discard VSync drops (`~66–138` expected over 165 s) with `2.30–4.27 ms` render latency and zero compute lag.
