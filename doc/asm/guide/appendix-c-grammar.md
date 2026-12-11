# Appendix C — Grammar

The grammar of KQA in EBNF. `EOL` is the end of a line: one statement per line, except
inside the braces and angle brackets of a type, which may span lines. Comments (`;` to the
end of the line) are ignored.

## C.1 Lexical elements

```ebnf
identifier   = ( letter | "_" | "$" ) { letter | digit | "_" | "$" | "#" | "." ( letter | "_" | "$" | digit ) }
             | "`" quoted_char { quoted_char } "`" ;     (* any name, the backquotes not in it *)
quoted_char  = ? any character but "`" and a line feed ? ;
slot_name    = "r" ( "0" | nonzero_digit { digit } ) ;      (* r0 … r255 *)
directive    = "." ( "text" | "data" | "bss" | "type" | "export" | "extern"
                   | "fn" | "local" | "frame" | "block" | "end"
                   | "package" ) ;
word         = ? any characters but a blank, ";", "=", "," and a line feed ? ;
                                   (* after .package, and after "from" on an .extern line *)
fingerprint  = "0x" hex_digit hex_digit … ;      (* 16 hexadecimal digits *)
integer      = decimal [ "u" ]
             | "0x" hex_digit { hex_digit }
             | "0o" octal_digit { octal_digit }
             | "0b" binary_digit { binary_digit } ;
float        = decimal "." decimal [ "f" ] | decimal "f" ;
decimal      = digit { digit } ;
string       = '"' { character | escape } '"' ;
char         = "'" [ character | escape | "\0" | "\u" integer ] "'" ;
escape       = "\n" | "\r" | "\t" | "\\" | "\'" | '\"' ;
keyword      = primitive | "true" | "false" | "null" | "struct" | "class" | "actor"
             | "extends" | "public" | "private" | "protected" | "virtual" | "static"
             | "forward" | "tuple" | "enum" | "variant" | "array" | "fn" | "future"
             | "iter" | "block" | "extern" | "export" | "required" | "native" | "float"
             | "interface" | "implements" | "transient" | "signal" | "exclusive" ;
primitive    = "int8" | "int16" | "int32" | "int64" | "uint8" | "uint16" | "uint32"
             | "uint64" | "float32" | "float64" | "bool" | "char" | "wchar" | "string"
             | "ptr" | "actor" | "future" ;          (* alone: an actor reference, a future *)
```

A keyword cannot be an identifier.

## C.2 File

```ebnf
file         = { header_line } [ type_section ] { section } ;
header_line  = export | extern | package ;
export       = ".export" [ "required" ] identifier [ "@" identifier ] EOL ;
extern       = ".extern" [ "native" ] identifier [ "@" identifier ]
               ( "fn" | "data" | "type" [ extern_kind ] | "label" ) [ origin ] EOL ;
origin       = "from" word [ word word ] [ "optional" ]   (* 25.6: library, package, version *)
               [ "=" fingerprint ] { "," word "=" fingerprint } ;   (* the symbol's, its members' *)
package      = ".package" word word EOL ;                (* 25.6: the package, its version *)
extern_kind  = "struct" | [ "flags" ] "enum" | "class" | "actor" "class" | "interface"
             | "actor" "interface" | primitive          (* 15.2: what the type is *)
             | "ptr" "<" type_ref ">"                    (* an alias of a composite type, in place, *)
             | "tuple" "<" type_ref { "," type_ref } ">"  (* its type_refs base types or types *)
             | "array" "<" type_ref "," integer ">"     (* of earlier .extern lines *)
             | fn_type | "future" "<" type_ref ">"
             | identifier ;                             (* an alias of the type of an earlier .extern line *)
section      = data_section | bss_section | text_section ;
data_section = ".data" EOL { identifier ":" type_ref data_value EOL } ;
bss_section  = ".bss" EOL { identifier ":" type_ref EOL } ;
data_value   = [ "+" | "-" ] ( integer | float ) | string | char
             | "true" | "false" | "null" ;
text_section = ".text" EOL { function } ;
```

## C.3 Types

```ebnf
type_section = ".type" EOL { ( type_decl | written_decl ) EOL } ;
written_decl = identifier "written" string ;              (* 5.15: the name the source writes *)
type_decl    = "forward" identifier ":" ( "struct" | [ "actor" ] ( "class" | "interface" ) )
             | identifier ":" type_spec ;
type_spec    = primitive                                     (* an alias *)
             | "string" "<" integer ">"
             | identifier                                    (* an alias *)
             | "ptr" "<" type_ref ">"
             | "struct" "{" field { "," field } "}"
             | [ "actor" | "exclusive" ] "class" [ "extends" identifier { "," identifier } ]
               [ "implements" identifier { "," identifier } ]
               "{" [ member { "," member } ] "}"
             | [ "actor" ] "interface" [ "extends" identifier { "," identifier } ]
               "{" [ member { "," member } ] "}"
             | "tuple" "<" type_ref { "," type_ref } ">"
             | [ "flags" ] "enum" "{" identifier "=" [ "-" ] integer { "," identifier "=" [ "-" ] integer } "}"
             | "variant" "<" integer ":" type_ref { "," integer ":" type_ref } ">"
             | "array" "<" type_ref "," integer ">"
             | fn_type
             | "future" "<" type_ref ">"
             | "stream" "<" type_ref ">" ;                     (* 5.11: a stream's handle *)
fn_type      = "fn" "(" [ type_ref { "," type_ref } ] ")" [ "->" type_ref ] ;
field        = identifier ":" type_ref ;
member       = [ visibility ] { "static" | "virtual" | "transient" | "signal" }
               ( identifier ":" type_ref | "@" [ identifier "." ] identifier ":" fn_type ) ;
                                                     (* `@I.m`: the method m of the interface I *)
visibility   = "public" | "private" | "protected" ;
type_ref     = primitive | "ptr" "<" type_ref ">" | identifier
             | "fnobj" "(" [ type_ref { "," type_ref } ] ")" [ "->" type_ref ] ;
                                                     (* 5.10: a function value, stored as __kq_funcobj *)
```

## C.4 Functions

```ebnf
function     = ".fn" identifier [ "@" [ identifier "." ] identifier ]
               "(" [ param { "," param } ] ")" [ "->" type_ref ]
               [ "handles" signal_ref { "," signal_ref } ] EOL   (* 19.6: the signals it receives *)
               [ ".local" EOL { local EOL } ]
               [ ".frame" integer EOL ]
               ".text" EOL
               body
               ".end" EOL ;
param        = identifier ":" type_ref ;
local        = identifier ":" type_ref [ "at" slot_name ] ;      (* at r<k>: its slot (8.2) *)
body         = { label | instruction | block } ;
block        = ".block" identifier EOL
               [ ".local" EOL { local EOL } ]
               ".text" EOL
               body
               ".end" EOL ;
label        = identifier ":" EOL ;
instruction  = mnemonic [ operand { ( "," | "|" ) operand } ] EOL ;
                                     (* "|" only in `try`: its next handler (18.2) *)
mnemonic     = identifier ;
```

## C.5 Operands

```ebnf
operand      = slot
             | [ modifier ] slot
             | [ modifier ] memory
             | immediate
             | primitive                                     (* a type operand *)
             | identifier [ "@" identifier ] ;               (* a name: a slot, a function,
                                                                a type, a label, Class.method,
                                                                Type.signal *)
signal_ref   = type_ref "." identifier ;                     (* a signal by its type and its name:
                                                                `handles` is a name elsewhere *)
slot         = slot_name | identifier ;
modifier     = "(" ( primitive | identifier ) ")" ;          (* identifier: a type of .type *)
memory       = "[" part { ( "+" | "-" ) part } "]" ;
part         = slot_name | identifier | integer ;
immediate    = [ modifier ] [ "+" | "-" ] ( integer | float )
             | [ modifier ] ( string | char | "true" | "false" | "null" ) ;
```

The forms of `memory` the instructions accept:

| Form | Meaning |
|---|---|
| `[p.x]` | the field `x` of the slot `p` (no displacement) |
| `(T) [p + d]` | the bytes at offset `d ≥ 0` of the slot `p`, as a `T` (the modifier is required) |
| `[g]` | the global `g` |

The operands each instruction takes are listed in [Appendix B](appendix-b-quick-reference.md)
and [Appendix A](appendix-a-opcode-reference.md).
