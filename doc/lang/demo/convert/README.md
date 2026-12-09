# Demo: `convert/01_radix_and_units` — Radix Conversions & Unit Scaling

## Overview
This demo illustrates the capabilities of the `convert` standard module in Koloq, including:
1. **Safe Parsing**: Converting strings to typed integers, floats, and booleans, catching `ConvertException` on malformed inputs or overflow.
2. **Arbitrary Radix Parsing**: Decoding numerical strings in bases from 2 to 36 (binary, octal, hexadecimal, and alphanumeric base-36).
3. **Radix Formatting**: Formatting native integer values into hexadecimal (`.to_hex()`), binary (`.to_bin()`), octal (`.to_oct()`), and custom radix representations (`.to_radix(36)`).
4. **Practical Use Case**: Implementing a digital storage unit formatter (Bytes, KiB, MiB, GiB) with fractional scaling.

## Structure
- `src/main.kq`: The complete Koloq implementation with clean English documentation.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p convert_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

## Sample Output
```text
==================================================
   Koloq Demo: convert (Radix & Unit Scaling)     
==================================================

--- 1. String to Typed Value Conversions ---
  [OK] Successfully parsed '42' as int32: 42
  [OK] Successfully parsed '-1024' as int32: -1024
  [ERROR] Failed to parse 'not_a_number' as int32:  
  [ERROR] Failed to parse '99999999999' as int32:  
  [OK] Successfully parsed 'true' as bool: true
  [OK] Successfully parsed 'FALSE' as bool: false
  [ERROR] Failed to parse 'maybe' as bool:  
  [OK] Parsed float64: 3.14159265

--- 2. Multi-Radix Parsing (Radix 2 to 36) ---
  Radix 16 ('0x7F') -> 127
  Radix  2 ('0b101010') -> 42
  Radix  8 ('0o755') -> 493
  Radix 36 ('koloq') -> 39328228

--- 3. Value to String Radix Formatting ---
  Decimal:     48879
  Hexadecimal: 0xbeef
  Binary:      0b1011111011101111
  Octal:       0o137357
  Base 36:     11pr

--- 4. Practical Unit Scaling (Storage Bytes) ---
  512 bytes  => 512 B
  7340032 bytes  => 7.0 MiB
  5368709120 bytes  => 5.0 GiB

[Demo convert completed successfully]
```
