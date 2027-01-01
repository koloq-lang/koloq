# Koloq Standard Library Demo: `sys`

This demonstration showcases the **`sys`** standard library module in Koloq, providing access to hardware resources, system capacity, and identity metrics.

---

## Features Covered

1. **Process & User Identity**:
   - Querying process ID via `sys.process_id()`.
   - Retrieving hostname via `sys.hostname()`.
   - Fetching user details: `sys.user_name()`, `sys.user_id()`, `sys.home_dir()`.
2. **Hardware Metrics**:
   - Querying logical CPU core count via `sys.cpu_count()`.
   - Retrieving memory page size via `sys.page_size()`.
   - Inspecting total installed physical RAM with `sys.total_memory()`.
   - Best-effort available RAM querying with `sys.available_memory()` wrapped in `try/catch` for non-Linux platforms where `SysException` is thrown.
3. **Filesystem Storage Capacity**:
   - Inspecting storage partition metrics with `sys.disk_usage(path)`.
   - Reading `DiskUsage` fields: `total`, `used`, `free`.
   - Calculating disk space utilization percentage.
4. **Load & CPU Usage**:
   - The load average over 1, 5 and 15 minutes with `sys.load_average()`, wrapped in `try/catch` for Windows, which has none.
   - The CPU busy share over half a second from two readings of `sys.cpu_times()`, with `sys.cpu_usage(before, after)`.
5. **Network Counters**:
   - Every interface's bytes received and sent with `sys.net_counters_all()` (`NetCounters`: `name`, `loopback`, `bytes_*`, `packets_*`).
   - The machine's traffic, loopbacks left out, with `sys.net_total()`, and a rate from two readings.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p sys_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

