# P2 缓存算法时延测试

比较 IHC、3L-Cache、SCORE、SCORE-INC、CacheTier、TDC、LRU 和 LFU 的请求处理时延。每轮从空缓存开始，先读入并展开轨迹，再记录算法处理时延。

**数据集**　正式实验使用 `P2.lis.txt`。

**运行**　用 Visual Studio 2022（MSVC 14.44）打开 `p2-cache-latency.sln`，生成 `Release | x64`，再从本工程目录运行。以下命令用 1024 个缓存块重复 5 轮。

```powershell
.\build\x64\Release\p2-cache-latency.exe ihc 1024 5 --trace "C:\traces\P2.lis.txt"
```

**输出**　`res/p2_latency_v3/<运行编号>/` 下的 `per_run.csv` 和 `summary.csv` 记录平均时延、抽样 P50/P95/P99 和吞吐量。
