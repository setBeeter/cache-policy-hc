# 集成 3L-Cache 的缓存仿真

在块 I/O 仿真中集成 3L-Cache，一种面向 Web 缓存的低开销学习型淘汰算法。可选 IHC、LRU、ARC、SCORE、ISCORE、TDC、TDC2 和 TierCache 作为对照。

[3L-Cache 官方源码](https://github.com/optiq-lab/3L-Cache/tree/main/3LCache) · [FAST 2025 原论文](https://www.usenix.org/conference/fast25/presentation/zhou-wenbin)

**数据集**　P2、OLTP 的 `.lis.txt` 轨迹。

**运行**　用 Visual Studio 2022（MSVC 14.44）打开 `cache-sim-3lcache.sln`，生成 `Release | x64`，再从本工程目录运行。容量按块输入，3L-Cache 按每块 4096 字节换算。

```powershell
.\build\x64\Release\cache-sim-3lcache.exe 3lcache 10000 "C:\traces\P2.lis.txt"
```

**输出**　控制台显示命中数、未命中数、命中率、淘汰次数和吞吐量。
