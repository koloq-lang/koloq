// Copyright (c) 2026 Koloq contributors
// SPDX-License-Identifier: MIT OR Apache-2.0
//
// Drives the playground in one browser (check.sh starts what it needs): each case puts its
// source and input in the page, presses Run (or Run then Stop) and prints what the page shows,
// between markers check.sh reads.
//
//   node check.mjs chrome  <page-url> <cases.json> <devtools-port>   headless Chrome, DevTools protocol
//   node check.mjs firefox <page-url> <cases.json> <playwright-dir>  Playwright's Firefox, headless
//   node check.mjs safari  <page-url> <cases.json> <webdriver-port>  Safari through safaridriver
//
//   cases.json: [{name, source, stdin, stopAfterMs}]
import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

const [browser, url, casesFile, extra] = process.argv.slice(2);
const cases = JSON.parse(fs.readFileSync(casesFile, "utf8"));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
// What a driver learns besides the cases (headers, the page's console), printed after them.
const notes = [];

// Each driver gives evaluate(expression) -> the value of a JavaScript expression in the page,
// and close().
async function chrome(port) {
  const target = await (await fetch(`http://127.0.0.1:${port}/json/new?${encodeURIComponent(url)}`, { method: "PUT" })).json();
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  let id = 0;
  const pending = new Map();
  const send = (method, params = {}) => new Promise((resolve) => {
    const i = ++id; pending.set(i, resolve); ws.send(JSON.stringify({ id: i, method, params }));
  });
  ws.onmessage = (e) => {
    const m = JSON.parse(e.data);
    if (m.id && pending.has(m.id)) { pending.get(m.id)(m.result); pending.delete(m.id); }
  };
  await new Promise((resolve) => { ws.onopen = resolve; });
  await send("Runtime.enable");
  return {
    evaluate: async (expression) =>
      (await send("Runtime.evaluate", { expression, returnByValue: true })).result.value,
    close: async () => ws.close(),
  };
}

async function firefox(dir) {
  const { firefox } = await import(pathToFileURL(path.join(dir, "node_modules", "playwright", "index.mjs")).href);
  const instance = await firefox.launch({ headless: true });
  const page = await instance.newPage();
  page.on("console", (m) => notes.push(`console ${m.type()}: ${m.text()}`));
  page.on("pageerror", (e) => notes.push(`page error: ${e.message}`));
  const response = await page.goto(url);
  const headers = response ? response.headers() : {};
  notes.push(`headers coop=${headers["cross-origin-opener-policy"]} coep=${headers["cross-origin-embedder-policy"]}`);
  return {
    evaluate: (expression) => page.evaluate(expression),
    close: () => instance.close(),
  };
}

async function safari(port) {
  const base = `http://127.0.0.1:${port}`;
  const call = async (method, where, body) => {
    const response = await fetch(base + where, {
      method, headers: { "Content-Type": "application/json" },
      body: body === undefined ? undefined : JSON.stringify(body),
    });
    const answer = await response.json();
    if (!response.ok) throw new Error("safaridriver: " + JSON.stringify(answer.value));
    return answer.value;
  };
  const session = (await call("POST", "/session", { capabilities: { alwaysMatch: { browserName: "safari" } } })).sessionId;
  await call("POST", `/session/${session}/url`, { url });
  return {
    evaluate: (expression) => call("POST", `/session/${session}/execute/sync`,
      { script: `return (${expression});`, args: [] }),
    close: () => call("DELETE", `/session/${session}`),
  };
}

const driver = browser === "chrome" ? await chrome(extra)
  : browser === "firefox" ? await firefox(extra)
  : browser === "safari" ? await safari(extra)
  : null;
if (!driver) throw new Error("unknown browser: " + browser);

// The page is ready once its manifest is read: the examples list is filled.
const ready = "!!document.getElementById('examples') && document.getElementById('examples').options.length > 0";
for (let i = 0; i < 300 && !(await driver.evaluate(ready)); i++) await sleep(100);
console.log("isolated " + await driver.evaluate("self.crossOriginIsolated"));
console.log("shared-array-buffer " + await driver.evaluate("typeof SharedArrayBuffer"));
// The colouring: the first example's tokens, coloured by the grammar (spans of a class), once
// the example is in the editor.
const coloured = "document.querySelectorAll('#highlight span[class]').length";
for (let i = 0; i < 50 && !(await driver.evaluate(coloured)); i++) await sleep(100);
console.log("highlight " + await driver.evaluate(coloured));

for (const c of cases) {
  await driver.evaluate(`(() => {
    document.getElementById('source').value = ${JSON.stringify(c.source)};
    document.getElementById('stdin').value = ${JSON.stringify(c.stdin || "")};
    document.getElementById('run').click();
    return true; })()`);
  if (c.stopAfterMs) {
    await sleep(c.stopAfterMs);
    await driver.evaluate("(() => { document.getElementById('stop').click(); return true; })()");
  }
  const start = Date.now();
  while (Date.now() - start < 120000) {
    await sleep(100);
    if (!(await driver.evaluate("document.getElementById('run').disabled"))) break;
  }
  const out = await driver.evaluate("document.getElementById('output').textContent");
  const status = await driver.evaluate("document.getElementById('status').textContent");
  console.log(`=== ${c.name}\n${out}=== status ${status}`);
}
for (const note of notes) console.log("note " + note);
await driver.close();
