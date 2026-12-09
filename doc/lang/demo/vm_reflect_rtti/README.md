# Koloq Runtime Type Introspection & Reflection (ORM Entity Inspector) Demonstrator

This demonstrator illustrates how to combine `lang.rtti` (Runtime Type Information) and `lang.reflect` to dynamically inspect class hierarchies, discover field schemas, read and mutate properties at runtime, and generate dynamic SQL statements without compile-time coupling.

---

## Key Concepts Demonstrated

1. **RTTI Type Introspection (`lang.rtti`)**:
   - Querying primitive and container types with `lang.rtti.type_of(val)`.
   - Inspecting container elements with `type_info.element_type()`.
   - Class inheritance reflection: `type_info.has_parent()`, `type_info.parent()`, and `type_info.is_derived_from()`.
   - Discovering declared fields and offsets via `type_info.fields()`.

2. **Universal Value Boxing & Unboxing (`lang.reflect.Any`)**:
   - Wrapping arbitrary instances into typed universal boxes with `lang.reflect.box(val)`.
   - Type verification with `any.is_a<T>()`.
   - Safe unboxing to concrete types via `any.unbox<T>()`.
   - Universal string formatting with `any.to_string()`.

3. **Dynamic Field Introspection & Mutation**:
   - Checking field existence with `lang.reflect.has_field(any, name)`.
   - Dynamic property reading via `lang.reflect.get_field(any, name)`.
   - In-place programmatic property mutation via `lang.reflect.set_field(any, name, box(new_val))`.

4. **Dynamic SQL DDL/DML Generation (Mini-ORM Pattern)**:
   - Reading entity schemas dynamically and assembling parameterized `INSERT INTO ...` statements across distinct domain models (`CustomerAccount`, `OrderRecord`).

5. **Reflection Guards & Exception Safety**:
   - Trapping `ReflectException` on attempts to access non-existent fields, assign incompatible field types, or unbox into incorrect class targets.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p vm_reflect_rtti_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

