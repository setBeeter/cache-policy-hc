# Ceph 缓存算法仿真

回放块 I/O 轨迹，统计缓存命中率。主程序运行 IHC，结合对象热度与区间复访估计选择淘汰块。目录还包含 LRU、ARC、SCORE、ISCORE、TDC、TDC2 和 TierCache 源码。

**数据集**　P1、P2、P4、DS1、OLTP 的 `.lis.txt` 轨迹。

**运行**　用 Visual Studio 2022 打开 `ihc-cache-sim.sln`，生成 `Release | x64`，再从本工程目录运行。第一个参数是缓存块数。

```powershell
.\build\x64\Release\ihc-cache-sim.exe 10000 "C:\traces\P2.lis.txt"
```

**输出**　`res/<运行编号>/summary.json` 记录 I/O 数、块访问数、命中数、未命中数和命中率。
