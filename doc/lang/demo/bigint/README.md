# Demo: `bigint` — Arbitrary-Precision Integers

## Overview
This demo demonstrates big integer arithmetic with the `bigint` module in Koloq:
1. **Unbounded Integer Factorials**: Multiplying arbitrary-precision integers to compute $50!$ (65 digits) and $100!$ (158 digits) without numerical overflow.
2. **High-Order Recurrences**: Computing exact terms of the Fibonacci sequence up to $F(300)$ using successive `.add()` operations.
3. **Modular Arithmetic for Cryptography**: Implementing a toy RSA asymmetric cipher using `.mod_pow(exponent, modulus)` to encrypt and decrypt a message and verifying that $M = (M^e \pmod N)^d \pmod N$.
4. **Radix 16 Hexadecimal Export**: Exporting giant multi-precision integers into hexadecimal with `.to_radix(16)`.

## Structure
- `src/main.kq`: The source program.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p bigint_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

