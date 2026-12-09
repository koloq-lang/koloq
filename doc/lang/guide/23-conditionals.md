# 23. Conditionals

Koloq provides `if` / `else if` / `else` for conditional execution. A branch may be
a single statement or a brace-delimited block.

## 23.1 Basic `if`

The parentheses around the condition are optional: `if (x > 1)` and `if x > 1` are the
same. The condition is a `bool`. A single-statement branch needs no braces.

```koloq
fn function_if(param : bool) {
    if (param)
        return
}

fn sign(x : int32) -> int32 {
    if x > 0 { return 1 }
    if x < 0 return -1
    return 0
}
```

## 23.2 `if` / `else`

```koloq
fn f(param : bool) {
    if (param) {
        return
    } else {
        // ...
    }
}
```

## 23.3 `else if` Chains

```koloq
fn classify(i : int8) {
    if (i == 0)
        function_if(true)
    else if (i < 0) {
        function_if(false)
    } else {
        function_if(true)
    }
}
```

## 23.4 Blocks vs Single Statements

Both forms are valid and can be mixed within the same chain:

```koloq
fn mixed(param : bool) {
    if (param)
        return            // single statement
    else
    {                     // block
        var i : int8 = 0
        // ...
    }
}
```

## 23.5 Nesting

Conditionals nest freely and combine with loops:

```koloq
fn main() {
    var i = 0
    if ( i == 0 ) {
        function_if(false)
    } else {
        function_if(true)
    }
}
```

## 23.6 The Conditional Expression

For value-producing decisions, prefer the ternary expression
`condition ? value : alternative` (see [Logical & Comparison
Operators](20-logical-comparison-operators.md)):

```koloq
var x : int32 = -4
var result : int32 = x > 0 ? x : -x
```
