# 16. Compilation policies

**Status: written (2026-12-03).** Rules marked *untested* have no test program yet.

A **compilation policy** is a file of rules that refuse some uses in a source: importing a
module, naming a type, calling a function or a method of a library. A team, a company or a
profile of the standard library writes one; the compiler is given it, and a use it refuses
is an error. Several policies apply together. A policy changes no binary: it refuses a
source or lets it through as it is.

Error tests named `regression/…` are in `tests/lang/regression/programs/`, their policies
in `tests/lang/regression/fixtures/policies/`.

## 16.1 The file

1. A policy is a TOML file named `<name>.policy.toml`. Its keys, all lowercase:
   `format` (the number `1`, required), `name` (required, `[a-z0-9][a-z0-9_-]*`: the
   policy's name in diagnostics), `about` (a sentence), `[code]` (the rules on the code),
   `[packages]` (reserved for the rules on packages: accepted, not read by the compiler).
   Any other key, another `format`, a missing `name`: `KQC-E377`, with the line.
   *(tested by `regression/policy__an_invalid_policy_file` and the unit tests of `kqtc.policy`)*
2. `[code]` takes `default` (`"allow"` or `"deny"`, default `"allow"`): what happens to a
   module no rule names -- a policy is a list of refusals (`allow`) or of permissions
   (`deny`); and `deduce` (a boolean, default `false`): a module no rule names is judged by
   what it imports (16.3).
3. `[[code.rule]]` is a rule on a name: `target` (required), `effect` (required),
   `message` (required for `deny` and `replace`: the reason, shown as written), `use`
   (required for `replace`, allowed for `deny`: what to use instead, shown as
   `help: use <use>`), `exceptions` (a list of modules the rule does not apply to).
   An unknown key, an unknown effect, a target that is not a name: `KQC-E377`.
4. A **target** is a dotted name: a module (`fs`), a sub-module (`net.http`), a
   declaration of a module -- a type (`log.FileSink`), a function (`lang.ffi.load`), a
   method (`io.file.File.write`) --, a method a library adds to a type of the language
   (`string.find`), or a module and every module under it (`net.*`, a `*` only at the end).
5. An **effect** is one of: `allow` (permitted), `host` (permitted, the host serves it),
   `deny` (refused), `replace` (refused, with what replaces it). `allow` and `host` are
   trust boundaries of the deduction (16.3).

## 16.2 Which rule applies

1. A rule on a module covers its declarations and their members, not its sub-modules;
   `m.*` covers `m` and every module under it. *(tested by `regression/policy__a_type_of_an_allowed_module`)*
2. **In one policy, the most precise rule wins**: the one whose target has the most
   segments, `m.*` counting less than `m`; of two as precise, the one that refuses. With
   `log` as `host` and `log.FileSink` as `deny`, `log.Logger` is permitted and
   `log.FileSink` refused.
3. **Between policies, all apply**: a use is refused as soon as one policy refuses it, and
   no policy relaxes the refusal of another.
   *(tested by `regression/policy__two_policies_apply_together`)*
4. A rule does not apply to the modules of its `exceptions`, nor to the modules nested in
   them; the module is the program or the module compiled, or for a deduction the module
   that imports. *(tested by `regression/policy__a_rule_does_not_apply_to_its_exceptions`)*
5. The implicit modules (`root`, `stdext`) are permitted unless a rule names them or
   one of their declarations.

## 16.3 What is checked

1. **Each import** is judged: a module a rule refuses is an error at the module's name in
   the `import` (`KQC-E376`). *(tested by `regression/policy__an_import_a_policy_denies`,
   `regression/policy__a_replaced_module_names_its_replacement`)*
2. A module no rule names is permitted by a policy whose `default` is `allow`. Under
   `deny`, it is refused unless the policy has `deduce = true` and everything its library
   imports is permitted, judged the same way, recursively. A module a rule permits (`allow`,
   `host`) stops the deduction: what it imports is not judged. The refusal names the chain
   of imports: `` `zcache` is refused by the policy `mesh`: cart imports zcache, which
   imports fs: <message> ``. A library is judged by its metadata: its sources are not needed.
   *(tested by `regression/policy__a_module_judged_by_its_imports`,
   `regression/policy__an_allowed_module_by_deduction`)*
3. **Each use of a declaration of another library** -- a type written, a function or a
   method called, a class constructed, a name read -- is judged by the rules whose target is
   below a module; it is an error where the name is written (`KQC-E376`). A rule on a whole
   module was applied at its import and is not reported again at each use.
   *(tested by `regression/policy__a_type_of_an_allowed_module`,
   `regression/policy__a_method_of_a_language_type`)*
4. Without a policy, nothing is read, nothing is checked, and the objects and binaries are
   those of a build without this chapter.

## 16.4 Generic rules on the code

A closed vocabulary of notions of the language, each a table of `[code]`; an unknown name
or requirement is `KQC-E377`. They are never deduced: they apply to the code of the program
or module compiled, unless a rule of the policy permits that module itself (`allow`, `host`).
A refusal names what it refuses and, for a class, what is wrong with it: `` the class `Line`
is refused by the policy `code`: its constructor must be one, without arguments: <message> ``
(`KQC-E376`, at the declaration or the type written).

1. `module-var` refuses a `var` of the program or of a module, not a `val`.
   *(tested by `regression/policy__a_module_variable`, `regression/policy__code_that_keeps_the_rules`)*
2. `pointer` refuses a `pointer<T>` written anywhere. *(tested by `regression/policy__a_pointer_type`)*
3. `int-to-pointer` refuses the cast of an integer to a pointer, which the language refuses
   already (`KQC-E230`): it names the intent of a policy, and refuses nothing more.
4. `[[code.derived]]` applies to every class of the unit that derives from `base`, at any
   depth; a `transient` or `static` field is not looked at; the first requirement broken is
   reported. `no-frozen-fields` refuses a field whose type is `frozen`, or holds one -- a
   parameter of its type (`array<frozen T>`), a field of a class it names that is neither
   `static` nor `transient`, at any depth. *(tested by `regression/policy__a_derived_class_not_exported`,
   `regression/policy__a_derived_class_with_a_field_not_portable`,
   `regression/policy__a_derived_class_built_with_arguments`,
   `regression/policy__a_derived_class_holding_an_exclusive_object`,
   `regression/policy__a_derived_class_holding_a_frozen_value`)*
5. `[[code.exports]]` applies to every exported actor class of the unit, not to an actor
   interface. *(tested by `regression/policy__an_exported_actor_without_a_contract`)*
6. `nondeterministic-val-initializer` refuses a `val` of the program or of a module whose
   initializer is not **deterministic**: its value must depend on nothing but the code. A
   **deterministic function** (a constructor, an operator) is one whose result depends on its
   arguments and its receiver alone: its body reads no module `var` and calls only
   deterministic functions -- not through a function value, not a method a subclass may
   redefine (`virtual`, `override`, `abstract`, of an interface), not an actor (a message,
   `spawn`). A deterministic native is one the compiler's catalog marks (no file, network,
   clock, randomness or terminal, no state kept between two calls, no data of the machine),
   and so is a function of the base library bound by `#extern` (the operations on strings and
   arrays, the exceptions of `root`). The compiler deduces the others, a recursion among
   them staying deterministic; a function of another library is deterministic when the
   library's metadata marks it so (its build deduced it). A generic function is judged where
   it is instantiated. A constructor is deterministic when its class's field initializers
   are too. A literal, an operator of the language and a map or an array written out are.
   The refusal names the first call that is not: `` the module value `greeting` is refused
   by the policy `code`: its initializer calls `announce`: <message> ``. The mode
   `kqvm --deterministic` makes a run reproducible, which is another thing: `random` and
   `time.now()` are never deterministic here. *(tested by `regression/policy__a_nondeterministic_module_value`,
   `regression/policy__module_values_that_are_not_deterministic`,
   `regression/policy__code_that_keeps_the_rules`)*

| table | keys | what it refuses |
|---|---|---|
| `[[code.construction]]` | `name` (`module-var`, `nondeterministic-val-initializer`), `message`, `use` | a module `var`; a module `val` whose initializer calls anything but a deterministic native (16.4 r. 6) |
| `[[code.type]]` | `name` (`pointer`), `message`, `use` | a `pointer<T>` written anywhere |
| `[[code.conversion]]` | `name` (`int-to-pointer`), `message`, `use` | a `cast` of an integer to a pointer |
| `[[code.derived]]` | `base` (a type), `message`, and the booleans `portable-fields`, `no-exclusive-fields`, `no-frozen-fields`, `implements-actor-interface`, `no-argument-constructor`, `exported` | for a class derived from `base`: a field that is not portable and not `transient`; an `exclusive` instance in a field; a `frozen` value in a field; no actor interface implemented; a constructor that is not the only one and without arguments; such a class not exported |
| `[[code.exports]]` | `actor-classes-derive-from` (a type), `actor-classes-implement-actor-interface` (a boolean), `message` | an exported actor class that does not derive from the type, or implements no actor interface |

## 16.5 Naming the policies

1. `kqc --policy <file>`, repeatable; `KOLOQ_POLICY`, files separated like `KOLOQ_LIB_DIR`
   (`:`, `;` under Windows), added to those of `--policy`; `kqc --policy-profile <name>`,
   a policy of the standard library, `<std>/policy/<name>.policy.toml`.
2. A file that does not exist: `` error[KQC-E377]: the policy file '<file>' does not exist ``.
   *(tested by `regression/policy__a_missing_policy_file`)*
3. The objects a build caches depend on the policies (their names and SHA-256): a unit
   compiled under no policy, or another, is compiled again.
4. `kqc --check-policy` with policies (`--policy`, `--policy-profile`, `KOLOQ_POLICY`) checks
   that each target of each rule names something in the libraries of the library path --
   a module (`m.*`: a module), a declaration of a module, a member of a type by its name
   (whatever its signature), a method an extension of `stdext` adds to a type of the
   language -- and compiles nothing: each target that names nothing, or names a library none
   holds, is `` FILE:LINE: error[KQC-E377]: `TARGET` names nothing in MODULE ``, and the exit
   status is 1. *(tested by `regression/policy__a_policy_checked_against_the_libraries` and
   the unit tests of `kqtc.policy`)*
5. In a build, a target of a rule that names nothing in a library the unit imports is a
   warning at the import (`KQC-W006`), once a rule: only the libraries the unit imports are
   read, and only when a rule names them. *(tested by `regression/policy__a_target_that_names_nothing`)*

## 16.6 Diagnostics

| code | when | text |
|---|---|---|
| `KQC-E376` | a use a policy refuses | `` `<name>` is refused by the policy `<policy>`: <message> ``, then `help: use <use>` when the rule gives one; in JSON (`--diagnostics=json`), `use <use>` is the `suggestion` |
| `KQC-E377` | a policy that cannot be read or is not valid; with `--check-policy`, a target that names nothing | `<file>:<line>: error[KQC-E377]: <what is wrong>` |
| `KQC-W006` | a target of a policy that names nothing in a library the unit imports | `` the target `<target>` of the policy `<policy>` (<file>:<line>) names nothing in <module> `` |

## 16.7 The policies of the standard library

1. The standard library ships its policies in `<std>/policy/` (`kqc --policy-profile
   <name>`). Its build checks each of them as `--check-policy` does, against the libraries
   it has just built: a target that names nothing stops the build.
2. **`mesh`** is the profile of the mobile packages of Koloq Actor Mesh. It refuses by
   default (`default = "deny"`, `deduce = true`) and classes each module of the library:
   **permitted** (`allow`) when it touches only the actor's memory, the node's clock and
   randomness; **served by the host** (`host`): `datetime`, `locale`, `i18n`, `resources`,
   `log`; **refused** (`deny`) otherwise, a service of the node replacing it. It refuses some
   declarations of permitted modules (`log.FileSink`, `log.ConsoleSink`, `ai.tool_specs`, the
   zip and tar parts of `compress`) and applies `module-var`, `nondeterministic-val-initializer`,
   `pointer` and `int-to-pointer`. The file is the list.
   *(tested by `regression/policy__the_mesh_profile`,
   `regression/policy__code_the_mesh_profile_permits`)*
3. **The audit without authority.** A library one of whose modules a policy of the library
   permits (`allow`) keeps no module `var`, in any of its modules: its build applies
   `module-var` to it, and a `var` stops the build. A policy changes no binary.
