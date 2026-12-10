# 0. Install and say hello

You install the toolchain, then you try your first lines of Koloq in `koloq-repl`, the
interactive prompt. No file, no build: you type a line and see its value.

## Install the toolchain

The **Koloq Development Kit** holds the compiler, the virtual machine, the package
manager and the tools. On Linux or macOS:

```sh
curl -fsSL https://koloq.org/install.sh | sh -s -- --pre
```

On Windows, in PowerShell:

```powershell
& ([scriptblock]::Create((irm https://koloq.org/install.ps1))) -Pre
```

`--pre` (`-Pre`) takes the newest release, a release candidate included; once a stable
version is out, you can leave it off. The installer says where it put the toolchain and how to
put its `bin` directory on your `PATH`. Homebrew, scoop, winget and Debian packages are
other ways in: the [download page](https://koloq.org/download/) lists them. Each file of a
release says where it was built: with the GitHub CLI, `gh attestation verify <file> -R
koloq-lang/koloq` checks that the release workflow of Koloq's repository built it.

Check it:

```sh
koloq --version
```

It prints the version you installed.

## Your first lines

Start the prompt:

```sh
koloq-repl
```

Type an expression, then Enter. `koloq-repl` prints its value and its type:

```koloq
1 + 2 * 3          // 7 : int32
```

A name is declared with `val` when its value never changes, `var` when it does:

```koloq
val name = "lamp"
var stock = 5
stock -= 2
```

A string puts the value of an expression between braces in its text. This is how most
programs print:

```koloq
"{name}: {stock} left"          // "lamp: 3 left" : string
```

Each value has a type, fixed when the name is declared. `stock` is an `int32`, a 32-bit
integer, because `5` is one. Integers divide as integers; a number with a point is a
`float64`:

```koloq
4500 / 100          // 45 : int32
7.0 / 2.0           // 3.5 : float64
```

Values have methods:

```koloq
name.len()          // 4 : int32
name.upper()        // "LAMP" : string
```

Now give `stock` a value of another type:

```koloq no-check
stock = "five"
```

```text
error[KQC-E240]: Invalid assignment: a value of type 'string' does not go in a place of type 'int32'
   | stock = "five"
   |       ^
```

The compiler refuses it before anything runs. Every error has a code, here `KQC-E240`;
the [list of error codes](../guide/appendix-i-error-codes.md) explains each one.

`:help` lists the prompt's commands: `:type <expression>` gives a type without the value,
`:doc <name>` the documentation of a standard library function. `:quit` (or Ctrl-D) ends the
session.

## The editor

Install **Visual Studio Code**, then its extension **Koloq Support**. It colors the
code, shows errors as you type, completes names and runs the debugger. Download
`koloq-vscode-0.20.0.vsix` from the [download page](https://koloq.org/download/), then:

```sh
code --install-extension koloq-vscode-0.20.0.vsix
```

or, in VS Code, *Extensions › … › Install from VSIX…*. The extension will also come from the
Visual Studio Marketplace. It needs the toolchain you installed above: *Koloq: Check
Toolchain* says which one it found, and it tells you when it is too old. Step 2 uses it; any other editor works for the rest.

## What you learned

- `koloq-repl` evaluates a line and prints its value and type.
- `val` declares a name whose value never changes, `var` one whose value does.
- `"{expression}"` puts a value in a string.
- Types are checked before the code runs, and every error has a code.

**Read next**: [Declarations and immutability](../guide/04-declarations-immutability.md),
[Primitive types](../guide/05-primitive-types.md), [the `koloq-repl` appendix](../guide/appendix-m-koloq-repl.md).
Next step: [1. A first program](01-a-first-program.md).
