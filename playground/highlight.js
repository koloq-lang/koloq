// Copyright (c) 2026 Koloq contributors
// SPDX-License-Identifier: MIT OR Apache-2.0
//
// The playground's syntax colouring: a small TextMate interpreter that reads the grammar of the
// VS Code extension (koloq.tmLanguage.json, a copy of the extension's), so that the page and the
// editor colour a program the same way. Nothing comes from another site: the grammar is a file
// of the playground, its patterns run as JavaScript regular expressions.
//
// What it runs of a grammar: `match`, `begin`/`end`, `name`, `contentName`, `captures`,
// `beginCaptures`, `endCaptures` (a capture with its own `patterns` included), `patterns`,
// `include` of `#name`, `$self` and `$base`. The patterns are Oniguruma's; the grammar uses
// none that JavaScript lacks except the possessive quantifiers (`*+`), read as greedy ones,
// which give the same result there.
//
//   const grammar = Highlight.compile(json);
//   const html = Highlight.html(grammar, source);   // <span class="…">…</span> per token
//
// The colours: each token gets the class of the innermost of its scopes the table below knows,
// the scopes the site's colouring (Shiki's github-light and github-dark themes) colours; the
// stylesheet gives each class its colour in the light and the dark theme.

"use strict";

const Highlight = (() => {
  // Scope prefix -> class, the longer prefix first.
  const CLASSES = [
    ["variable.parameter", "p"],
    ["variable.language", "n"],
    ["variable", ""],
    ["markup.bold", "b"],
    ["markup.italic", "i"],
    ["comment", "c"],
    ["constant", "n"],
    ["entity", "f"],
    ["keyword", "k"],
    ["storage", "k"],
    ["string", "s"],
  ];

  function classOf(scopes) {
    for (let i = scopes.length - 1; i >= 0; i--) {
      for (const [prefix, cls] of CLASSES) {
        const s = scopes[i];
        if (s === prefix || s.startsWith(prefix + ".")) return cls;
      }
    }
    return "";
  }

  // Oniguruma to JavaScript: the possessive quantifiers become greedy ones.
  function regex(source) {
    const js = source.replace(/(\*|\+|\?|\})\+/g, "$1");
    return new RegExp(js, "dg");
  }

  function compile(json) {
    const repository = json.repository || {};
    const cache = new Map();
    const rule = (r) => {
      if (cache.has(r)) return cache.get(r);
      const out = { name: r.name, contentName: r.contentName };
      cache.set(r, out);
      if (r.include) out.include = r.include;
      if (r.match) out.match = regex(r.match);
      if (r.begin) {
        out.begin = regex(r.begin);
        out.end = r.end ? regex(r.end) : null;
      }
      out.captures = captures(r.captures);
      out.beginCaptures = captures(r.beginCaptures || r.captures);
      out.endCaptures = captures(r.endCaptures || r.captures);
      out.patterns = (r.patterns || []).map(rule);
      return out;
    };
    const captures = (c) => {
      if (!c) return null;
      const out = {};
      for (const [k, v] of Object.entries(c)) out[k] = { name: v.name, patterns: v.patterns ? v.patterns.map(rule) : null };
      return out;
    };
    const top = { patterns: (json.patterns || []).map(rule), scope: json.scopeName };
    const repo = {};
    for (const [k, v] of Object.entries(repository)) repo[k] = rule(v);
    top.repository = repo;
    top.self = { patterns: top.patterns };
    return top;
  }

  // The rules a list of patterns stands for: includes resolved, containers opened.
  function flatten(grammar, patterns, out = [], seen = new Set()) {
    for (const p of patterns) {
      if (p.include) {
        const target = p.include === "$self" || p.include === "$base" ? grammar.self
          : p.include.startsWith("#") ? grammar.repository[p.include.substring(1)] : null;
        if (target) flatten(grammar, [target], out, seen);
      } else if (p.match || p.begin) {
        if (!out.includes(p)) out.push(p);
      } else if (p.patterns.length && !seen.has(p)) {
        seen.add(p);
        flatten(grammar, p.patterns, out, seen);
      }
    }
    return out;
  }

  const scopesOf = (base, name) => (name ? base.concat(name.split(" ")) : base);

  // The tokens of one matched text: its scopes, then each capture's over its part.
  function emitMatch(grammar, m, base, caps, emit) {
    const start = m.index, text = m[0];
    if (!text.length) return;
    const layers = new Array(text.length).fill(null).map(() => base);
    const nested = [];
    if (caps) {
      for (let g = 0; g < m.length; g++) {
        const c = caps[String(g)];
        if (!c || !m.indices[g]) continue;
        const [s, e] = m.indices[g];
        for (let i = s - start; i < e - start; i++) layers[i] = scopesOf(layers[i], c.name);
        if (c.patterns) nested.push([s - start, e - start, c.patterns]);
      }
    }
    let i = 0;
    while (i < text.length) {
      const inner = nested.find(([s]) => s === i);
      if (inner) {
        const [s, e, patterns] = inner;
        tokenizeLine(grammar, text.substring(s, e), [{ patterns, scopes: layers[s], end: null }], emit, true);
        i = e;
        continue;
      }
      let j = i + 1;
      while (j < text.length && layers[j] === layers[i] && !nested.some(([s]) => s === j)) j++;
      emit(text.substring(i, j), layers[i]);
      i = j;
    }
  }

  // One line (its "\n" included, as TextMate gives it), from the state `stack`; the stack is
  // updated for the next line. `local`: a capture's text, whose rules end with it.
  function tokenizeLine(grammar, line, stack, emit, local = false) {
    let pos = 0;
    let guard = 0;
    while (pos < line.length && guard++ < 10000) {
      const frame = stack[stack.length - 1];
      const rules = frame.flat || (frame.flat = flatten(grammar, frame.patterns));
      let best = null, bestRule = null, isEnd = false;
      if (frame.end) {
        frame.end.lastIndex = pos;
        const m = frame.end.exec(line);
        if (m) { best = m; isEnd = true; }
      }
      for (const r of rules) {
        const re = r.match || r.begin;
        re.lastIndex = pos;
        const m = re.exec(line);
        if (m && (!best || m.index < best.index)) { best = m; bestRule = r; isEnd = false; }
        if (best && best.index === pos && !isEnd) break;
      }
      if (!best) {
        emit(line.substring(pos), frame.contentScopes || frame.scopes);
        pos = line.length;
        break;
      }
      if (best.index > pos) emit(line.substring(pos, best.index), frame.contentScopes || frame.scopes);
      const after = best.index + best[0].length;
      if (isEnd) {
        emitMatch(grammar, best, frame.scopes, frame.rule.endCaptures, emit);
        if (stack.length > 1) stack.pop();
      } else if (bestRule.match) {
        emitMatch(grammar, best, scopesOf(frame.contentScopes || frame.scopes, bestRule.name), bestRule.captures, emit);
      } else {
        const scopes = scopesOf(frame.contentScopes || frame.scopes, bestRule.name);
        emitMatch(grammar, best, scopes, bestRule.beginCaptures, emit);
        const contentScopes = bestRule.contentName ? scopesOf(scopes, bestRule.contentName) : null;
        // An end with no pattern of its own never ends: the rule stays to the end of the text.
        stack.push({ rule: bestRule, patterns: bestRule.patterns, end: bestRule.end, scopes, contentScopes });
      }
      // A match of nothing that changed no state would match again at the same place.
      if (after === pos && (isEnd || bestRule.match)) {
        emit(line.substring(pos, pos + 1), frame.contentScopes || frame.scopes);
        pos += 1;
      } else {
        pos = after;
      }
    }
    if (local) stack.length = 1;
  }

  function escape(text) {
    return text.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
  }

  // The source as HTML: a span per run of text of one class.
  function html(grammar, source) {
    const stack = [{ patterns: grammar.patterns, scopes: [grammar.scope], end: null }];
    let out = "", run = "", runClass = "";
    const flush = () => {
      if (!run) return;
      out += runClass ? `<span class="${runClass}">${escape(run)}</span>` : escape(run);
      run = "";
    };
    const emit = (text, scopes) => {
      const cls = classOf(scopes);
      if (cls !== runClass) { flush(); runClass = cls; }
      run += text;
    };
    const lines = source.split("\n");
    lines.forEach((line, i) => {
      tokenizeLine(grammar, line + "\n", stack, (text, scopes) => {
        const nl = text.endsWith("\n");
        const body = nl ? text.substring(0, text.length - 1) : text;
        if (body) emit(body, scopes);
        if (nl && i < lines.length - 1) emit("\n", [grammar.scope]);
      });
    });
    flush();
    return out;
  }

  return { compile, html, classOf };
})();

if (typeof module !== "undefined") module.exports = Highlight;
