# 2. Grammar

**Status: audited (2026-10-31).** Derived from the parser of the native compiler
(`toolchain/kqtc/frontend/parser/`) and checked with probe programs; the guide's
appendix A is superseded by this chapter.

Notation: `::=` defines, `|` separates choices, `[ x ]` is optional, `{ x }` repeats zero
or more times, quoted text is a terminal, `(* … *)` is a constraint stated in words.
Tokens are defined in chapter 1; what each construct means, in the chapters named.

## 2.1 Compilation unit

```
unit           ::= { top_item }
top_item       ::= [ 'export' [ 'required' ] ] [ 'exclusive' ] [ 'partial' ] top_decl
                 | [ 'partial' ] 'actor' class_decl
                   (* 'partial' before a class_decl or 'actor' only, 8.12;
                      'exclusive' before a class_decl only, 8.15 *)
top_decl       ::= 'program' identifier
                 | 'module' path
                 | import_decl
                 | var_decl | const_decl | typedef_decl | typealias_decl
                 | function_decl | class_decl | struct_decl | enum_decl
                 | extension_decl | interface_decl | directive
import_decl    ::= 'import' name { '.' name } [ 'as' identifier ]
```

1. A file has one `program` or `module` header (12.1); a program's name is one
   identifier, a module's may be dotted. Without a header, the program is named after
   its file.
2. A top level holds declarations only: no statement runs outside a function.
3. `as` is no reserved word: it has a meaning after the path of an import only (12.2
   rule 5).
4. `partial` is no reserved word either: it has a meaning before `class` or `actor` at
   the top level only (8.12); everywhere else it is a name.

## 2.2 Annotations

```
directive      ::= '#' identifier '(' [ dir_arg { ',' dir_arg } ] ')'
dir_arg        ::= identifier [ '=' literal ]
```

An annotation stands on its own line before the declaration it applies to (12.4).

## 2.3 Declarations

```
var_decl       ::= ( 'var' | 'val' ) binding { ',' binding }
                 | ( 'var' | 'val' ) target '=' value      (* in a function, 4.6 *)
target         ::= '(' target_elem { ',' target_elem } ')' | '{' identifier { ',' identifier } '}'
target_elem    ::= identifier [ ':' type ] | '_' | target
binding        ::= identifier [ ':' type ] [ '=' value ]
value          ::= 'await' expression [ 'within' expression ] | [ 'async' ] expression | match_value
                 | try_value
match_value    ::= 'match' '(' expression ')' '{' { pattern [ 'if' expression ] ':' ( expression | 'throw' expression ) } '}'
try_value      ::= 'try' expression catch_value { catch_value }
catch_value    ::= 'catch' [ '(' identifier ':' type { '|' type } ')' ] ( expression | 'throw' expression )
const_decl     ::= 'const' identifier [ ':' type ] '=' expression
                   { ',' identifier [ ':' type ] '=' expression }
typedef_decl   ::= 'typedef' identifier [ '<' type_params '>' ] ( struct_decl | enum_decl | sum_variant | type )
sum_variant    ::= 'variant' '<' case { ',' case } '>'
case           ::= 'struct' identifier '{' [ field { ',' field } ] '}' | type
                   (* a struct written in line is a case of the typedef, 3.8 rule 7 *)
typealias_decl ::= 'typealias' identifier [ '<' type_params '>' ] type

function_decl  ::= 'fn' [ parent '.' ] identifier [ '<' type_params '>' ]
                   '(' [ params ] ')' [ handles ] [ 'var' ] [ '->' type ] block
                   (* the block is absent when #native or #extern binds the function;
                      `handles` in a method of a class only, 11.13; `parent '.'`, the
                      interface of an explicit implementation, in a class only, 15.3 *)
handles        ::= 'handles' path '.' identifier { ',' path '.' identifier }
signal_decl    ::= 'signal' identifier '(' [ params ] ')'
                   (* in an actor class or an actor interface, 11.13 *)
params         ::= param { ',' param }
param          ::= [ 'var' | 'val' ] identifier ':' type [ '=' expression ]
type_params    ::= type_param { ',' type_param }
type_param     ::= identifier [ constraint ]
constraint     ::= 'is' type | 'is' 'actor' 'interface' | 'is' 'not' 'exclusive'
                 | 'isfrom' type

struct_decl    ::= 'struct' [ path ] [ '<' type_params '>' ] '{' [ field { ',' field } ] '}'
field          ::= [ 'var' ] identifier ':' type
enum_decl      ::= 'enum' [ path ] '{' enum_value { ',' enum_value } '}'
enum_value     ::= identifier [ '=' value_expr ]

class_decl     ::= 'class' identifier [ '<' type_params '>' ]
                   [ 'extends' parent { ',' parent } ]
                   [ 'implements' parent { ',' parent } ] '{' { class_member } '}'
interface_decl ::= [ 'actor' ] 'interface' identifier [ '<' type_params '>' ]
                   [ 'extends' parent { ',' parent } ] '{' { interface_member } '}'
interface_member ::= 'fn' identifier '(' [ params ] ')' [ 'var' ] [ '->' type ]
                 | 'operator' op_symbol '(' [ params ] ')' [ '->' type ]
                 | signal_decl
parent         ::= path [ '<' type { ',' type } '>' ]
class_member   ::= { 'private' | 'protected' | 'static' | 'virtual' | 'override' }
                   [ 'transient' ] member
                   (* 'transient' before a var_decl only, not 'static', 8.14 *)
member         ::= var_decl | const_decl | typedef_decl | typealias_decl
                 | struct_decl | enum_decl | directive
                 | 'fn' 'init' '(' [ params ] ')' [ 'var' ] block
                 | function_decl
                 | 'operator' op_symbol '(' [ params ] ')' [ '->' type ] block
                 | signal_decl
op_symbol      ::= '+' | '-' | '*' | '/' | '/:' | '%' | '==' | '!=' | '<' | '<=' | '>' | '>='

extension_decl ::= 'extension' '<' identifier ':' identifier ( 'is' | 'isfrom' ) type '>'
                   [ 'implements' parent { ',' parent } ]
                   '{' { function_decl | 'operator' op_symbol '(' [ params ] ')' [ '->' type ] block } '}'
```

1. In a struct, an enum or a list of parameters, items are separated by `,`; a line end
   alone does not separate them, and a trailing `,` is an error.
2. A class body holds members only: a line that does not begin one (`return 5`, `1 + 2`,
   an `if`) is an error. A modifier is written once, and a member is not both
   `private` and `protected`.
3. **A type parameter written again adds a constraint to it**: `<T isfrom Hashable, T
   isfrom Equatable<T>>` declares one parameter `T` with two constraints. The entries of
   one parameter are written one after the other, and each one written again has a
   constraint: `<T isfrom A, U, T isfrom B>` and `<T, T>` are `KQC-E114`. The parameters
   are in the order of their first entry (3.13, 15.9). *(tested by
   `regression/lcg__a_parameter_written_again_after_another`,
   `regression/lcg__a_parameter_written_again_without_a_constraint`)*
4. After `is`, `actor` followed by the identifier `interface` is the family of the actor
   interfaces (3.4), not a type.
5. After `is`, `not` followed by `exclusive` asks a type whose values may be copied
   (3.13); it is the one negative constraint, and `not` combines with no other.
6. **A method named after an interface** (`fn cart_api.v2.CartApi.total()`,
   `fn Ordered<Weight>.rank(other : Weight)`): the path before the last `.` is the
   interface, written as a type, whose method it implements explicitly (15.3 rules 6 to
   8); a function outside a class is not named so.

## 2.4 Types

```
type           ::= 'int8' | 'int16' | 'int32' | 'int64'
                 | 'uint8' | 'uint16' | 'uint32' | 'uint64'
                 | 'float32' | 'float64' | 'bool' | 'char'
                 | 'string' [ '<' value_expr '>' ]
                 | 'array' '<' type [ ',' value_expr ] '>'
                 | 'map' '<' type ',' type '>'
                 | 'tuple' '<' type { ',' type } '>'
                 | 'variant' '<' type { ',' type } '>'
                 | 'pointer' '<' type '>' | 'iterator' '<' type '>' | 'future' '<' type '>'
                 | 'stream' '<' type '>'
                   (* `stream` names a type before `<` only: it is no keyword, 11.15 *)
                 | 'frozen' type
                 | 'fn' '(' [ type { ',' type } ] ')' [ '->' type ]
                 | 'struct' path [ '<' type { ',' type } '>' ]
                 | 'enum' path
                 | path [ '<' type { ',' type } '>' ]
                 | 'int' | 'float' | 'signed' | 'unsigned' | 'numeric'
```

A `>>` that closes two type lists counts as two `>`. The families (last line) are types
for tests and constraints (3.4), not for variables.

## 2.5 Statements

```
block          ::= '{' { block_item } '}'
block_item     ::= var_decl | const_decl | typedef_decl | typealias_decl
                 | struct_decl | enum_decl | directive | statement
branch         ::= block | simple_stmt
statement      ::= simple_stmt
                 | 'throw' expression [ 'from' expression ]
                 | 'rethrow'
                 | 'emit' path '(' args
                 | ( 'subscribe' | 'unsubscribe' ) postfix '.' identifier
                 | ( 'subscribe' | 'unsubscribe' ) path '.' identifier 'from' expression
                   (* in a method of an actor class, 11.13 *)
simple_stmt    ::= 'return' [ value ] | 'yield' expression
                 | 'break' [ identifier ] | 'continue' [ identifier ]
                   (* the identifier on the keyword's line: a label, 6.6 rule 1 bis *)
                 | 'if' expression branch [ 'else' ( if_stmt | branch ) ]
                 | [ identifier ':' ] 'while' expression branch
                 | [ identifier ':' ] 'for' [ 'var' ] identifier 'in' expression branch
                 | [ identifier ':' ] 'for' ( 'var' | 'val' ) target 'in' expression branch
                 | 'using' '(' identifier '=' expression { ',' identifier '=' expression } ')' block
                 | [ identifier ':' ] 'for' 'await' [ 'var' ] identifier 'in' expression
                   [ 'within' expression ] branch
                 | 'match' '(' expression ')' '{' { pattern [ 'if' expression ] ':' branch } '}'
                 | 'try' block { catch } [ 'else' block ] [ 'finally' block ]
                 | expr_stmt
catch          ::= 'catch' [ '(' identifier ':' type { '|' type } ')' ] block
pattern        ::= pattern_item { ',' pattern_item } | '_'
pattern_item   ::= expression | '(' pattern_part { ',' pattern_part } ')'
                 | '{' IDENT ':' pattern_part { ',' IDENT ':' pattern_part } '}'
pattern_part   ::= pattern_item | '_'
expr_stmt      ::= '_' '=' value
                 | 'await' expression [ 'within' expression ] | 'async' expression
                 | 'async' expression [ 'within' expression ] 'replyto' 'self' '.' identifier
                 | '(' target { ',' target } ')' '=' expression
                 | path [ '++' | '--' | '=' value | compound_op expression ]
compound_op    ::= '+=' | '-=' | '*=' | '/=' | '%=' | '&=' | '|=' | '^=' | '<<=' | '>>='
target         ::= identifier | '_'
```

1. A statement ends where its grammar ends; a line end is not a terminator, so an
   expression may continue on the next line. `;` separates two statements on one line
   only (6.1).
2. A single-statement branch (`if c return`) cannot be a declaration, a `throw` or a
   `rethrow`; write a block.
3. A statement begins with a keyword, a path or a literal (`"done".log()`): `new X()`, `spawn<T>()` or `(e).m()`
   cannot stand alone; assign or discard the value (`_ = …`).
4. The compound assignments are the ten of `compound_op` (6.1 rule 2); `++` and `--` are
   postfix only.
5. A `try` needs at least one `catch`, `else` or `finally`; the parentheses of `match`
   are required, those of `if`, `while` and `for` are not.

## 2.6 Expressions

From the loosest to the tightest (5.2):

```
expression     ::= 'new' type [ '(' args ]
                 | 'spawn' '<' type '>' [ '(' [ spawn_arg { ',' spawn_arg } [ ',' ] ] ')' ]
                 | ternary
ternary        ::= coalesce [ '?' expression ':' expression ]
coalesce       ::= or_expr [ '??' coalesce ]
or_expr        ::= and_expr { ( 'or' | '||' ) and_expr }
and_expr       ::= not_expr { ( 'and' | '&&' ) not_expr }
not_expr       ::= [ 'not' ] comparison
comparison     ::= bit_or { ( '==' | '!=' | '<' | '>' | '<=' | '>=' | 'is' | 'isfrom' | 'in' ) bit_or }
bit_or         ::= bit_xor { '|' bit_xor }
bit_xor        ::= bit_and { '^' bit_and }
bit_and        ::= range { '&' range }
range          ::= shift [ ( '..' | '..=' ) shift ]
shift          ::= additive { ( '<<' | '>>' ) additive }
additive       ::= term { ( '+' | '-' ) term }
value_expr     ::= additive
term           ::= factor { ( '*' | '/' | '/:' | '%' ) factor }
factor         ::= { '-' | '+' | '~' | 'not' } operand
operand        ::= path { '?.' part { '.' part } }
                 | ( 'mov' | 'clone' | 'freeze' ) factor
                 | 'cast' '<' type '>' '(' expression ')' [ postfix ]
                 | '(' expression ')' [ postfix ]
                 | '(' expression ',' expression { ',' expression } ')'
                 | '[' [ expression { ',' expression } ] ']' [ chain ]
                 | '{' [ entry { ',' entry } ] '}' [ chain ]
                 | path '{' [ identifier ':' expression { ',' identifier ':' expression } ] '}' [ chain ]
                 | '|' lambda_params '|' [ '->' type ] '{' ( expression | { statement } ) '}'
                 | type | ( 'enum' | 'struct' ) path
                 | literal [ chain ]
entry          ::= value_expr ':' expression
lambda_params  ::= [ lambda_param { ',' lambda_param } ]
lambda_param   ::= [ 'var' | 'val' ] identifier [ ':' type ]
spawn_arg      ::= ( 'pool' | 'name' ) ':' expression | expression
literal        ::= int_lit | float_lit | string_lit | raw_string | char_lit
                 | 'true' | 'false' | 'nil'

path           ::= '@' ( part | '(' path ')' )
                 | '&' ( part | '(' path ')' )
                 | part { '.' part }
part           ::= head { call | generic_call | index }
head           ::= [ 'self' '.' | 'super' [ '<' parent '>' ] '.' | 'global' '.' ] name
name           ::= identifier | 'init' | 'self' | 'actor'
call           ::= '(' args
generic_call   ::= '<' type { ',' type } '>' '(' args
args           ::= [ arg { ',' arg } [ ',' ] ] ')'
arg            ::= [ identifier '=' ] expression
index          ::= '[' slice ']'
slice          ::= expression [ ':' [ expression ] ] | ':' [ expression ]
chain          ::= ( '.' | '?.' ) part { ( '.' | '?.' ) part }
postfix        ::= chain | index { index }
```

1. **Prefix operators apply to the whole postfix chain**: `-b.get()` is `-(b.get())`.
1 bis. **`?.` and `??` are one token each**, written without a space (5.7 bis); `?.` follows
   any operand that a `.` may follow, a literal, a cast and a parenthesized expression
   included.
2. **`new` and `spawn` take the whole expression** when they begin it: `new Box(3).get()`
   is not a call of `get` on the new box; give the value a name first. A class is made by
   a constructor, with its parentheses: `new C()`, not `new C`.
3. **The keys of a map or a struct literal, an enum value, an array size and `N` of
   `string<N>` are `value_expr`**, the additive level: a comparison, a logical, bitwise or
   shift operator, a range or a conditional there must be parenthesized (`{(a ? "x" : "y"):
   1}`) -- in a key, the `:` of a conditional would end the key. The elements of a list
   and the values of a map or a struct literal are whole expressions (`[a == 1, b ? "y" :
   "z"]`, `{k: n > 0}`); a range is not one of them, it holds no values. *(tested by
   `compiler_fixes__list_elements_and_map_values_are_expressions`)*
4. **A call's `(` is on the line of the callee**; on the next line it begins a new
   expression.
5. `<` after a name is read as type arguments when the matching `>` is followed by `(`
   or `.` (`f<int32>(x)`, `Box<int8>.make()`); otherwise it is the comparison. A
   comparison written `a < b and c > (d)` is read as type arguments: parenthesize it.
6. A struct literal and a map literal share one syntax; a bare identifier before `:` is
   a field name. A path of two names or more before `{` is the literal of a case
   (`Shape.Circle { r: 1.0 }`, 3.8 rule 8) when `}` or a name and `:` follow the `{` --
   but in the condition of an `if` or a `while` and in what a `for` walks, where that `{`
   opens the block: there the literal is parenthesized (`if s == (Shape.Empty { })`).
7. A trailing `,` is allowed in the arguments of a call or a `spawn`, nowhere else.
8. There is no `!` operator (`not`), and no conversion written `int32(x)` (`cast`).
