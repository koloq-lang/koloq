# Embedded Relational Database & ACID Transactions (`db`)

A comprehensive demonstration of Koloq's standard relational database client, covering in-memory SQLite connections, schema definitions, typed parameterized queries, prepared statements, cursor iteration, and ACID transaction guarantees.

## Features Covered

1. **Database Connection Lifecycle**: Initializing embedded SQLite storage with `db.open("sqlite", ":memory:")`.
2. **DDL & Execution Outcomes**: Creating tables and inspecting execution metrics via `struct db.ExecResult` (`rows_affected`, `last_insert_id`).
3. **Parameterized SQL & Value Constructors**: Safe parameter bindings preventing SQL injections with typed constructors: `db.string_val()`, `db.int_val()`, `db.float_val()`, `db.bool_val()`, `db.bytes_val()`, and `db.null_val()`.
4. **Prepared Statement Reusability**: Preparing templates with `conn.prepare()` and reusing `Statement` handles across multiple parameter batches.
5. **Cursor Iteration & Typed Accessors**: Traversing query results (`Rows.next()`), checking for null values (`is_null()`), accessing values by column name (`get_int`, `get_string`, `get_float`, `get_bytes`; `get_int_at` and its kin take an ordinal index), and reading column metadata (`columns()`).
6. **ACID Transactions**:
   - Atomic commits via `conn.begin()` and `tx.commit()`.
   - Reverting uncommitted modifications via `tx.rollback()`.
7. **BLOB Payloads**: Storing and retrieving raw binary byte arrays.
8. **Constraint Violation Handling**: Intercepting relational schema constraint breaches (such as duplicate `UNIQUE` keys) via `db.DbException` and its portable `kind` (`db.DbErrorKind.UNIQUE`).
9. **Connection Pool**: a `db.Pool` actor lends the connections of one database to two worker actors (`acquire()`, `release(mov c)`), at most two open at once; `stats()` tells what it holds, `close()` ends it.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p db_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

