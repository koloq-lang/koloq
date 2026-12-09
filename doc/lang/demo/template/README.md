# Koloq Text Template Engine Demonstrator

This demonstrator shows runtime text templating, variable substitution, nested object traversal, conditionals (`if`/`else`), loops (`for`), and HTML escaping for static websites, reports, and notification engines using `template`.

---

## Key Concepts Demonstrated

1. **Compile / Render Architecture**:
   - Compiling source templates into reusable AST structures via `template.compile(source)`.
   - Reusing a single compiled `Template` instance across multiple render contexts for high throughput.

2. **Template Syntax & Control Flow**:
   - Variable substitution: `@{ user.full_name }` (including nested object traversal `@{ node.hostname }`).
   - Conditional rendering: `@{ if condition } ... @{ else } ... @{ end }`.
   - Iteration: `@{ for item in list } ... @{ end }` over JSON arrays.

3. **Output Escaping Modes (`EscapeMode`)**:
   - `EscapeMode.HTML`: Escapes `< > & " '` into entities (`&lt;`, `&gt;`, `&amp;`, `&quot;`, `&#39;`) to neutralize XSS in web applications and HTML reports.
   - `EscapeMode.NONE`: Direct raw text output for CLI alerts, markdown, and config generation.

4. **Context Construction via `encoding.json`**:
   - Dynamic context building using `json_object()`, `json_array()`, `json_string()`, and `json_bool()`.

5. **Error Recovery & Guardrails**:
   - Trapping `TemplateException` on syntax errors (unclosed delimiters, orphan `else`/`end`, malformed `for` headers) and render errors (missing context variables).

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p template_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

