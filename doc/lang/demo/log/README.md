# Koloq Structured Multi-Output Logging Demonstrator

This demonstrator illustrates leveled logging, severity thresholds, structured contextual fields, and pluggable multi-destination sinks (Console, File, and custom in-memory JSON buffers) using `log`.

---

## Key Concepts Demonstrated

1. **Severity Hierarchy & Level Filtering (`Level`)**:
   - Standard ordered severity levels: `TRACE`, `DEBUG`, `INFO`, `WARN`, `ERROR`, `FATAL`.
   - Threshold enforcement: `logger.set_level(Level.DEBUG)` automatically discards messages below the threshold.
   - Fast guard evaluation via `logger.is_enabled(Level.TRACE)` to bypass expensive message formatting when logging is inactive.

2. **Pluggable Output Sinks (`Sink`)**:
   - `ConsoleSink`: Standard output routing (`WARN`, `ERROR`, and `FATAL` directed to `stderr`; others to `stdout`).
   - `FileSink`: Direct append-mode file logging with explicit `flush()` and `close()` lifecycle methods.
   - Custom Sinks: Extending the base `log.Sink` class (e.g. `JsonMemorySink`) to capture log lines into structured in-memory collections or telemetry queues.

3. **Structured Contextual Logging (`with_field`)**:
   - Creating enriched scoped loggers via `logger.with_field(key, value)`.
   - Propagating correlation identifiers across subsystems (`req_id`, `tenant`, `ip`, `subsystem`).
   - Immutable builder semantics preserving the parent logger's configuration.

4. **Error Handling & Resource Management**:
   - Trapping `LogException` on unwriteable or invalid file paths.
   - Safe cleanup of the file sink and the log file it wrote.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p log_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

