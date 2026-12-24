# Testing

## Every change

```bash
lyncb check
```

It compiles everything and finds unknown fields, calls, components, annotations and permissions.

## A running app

There is no test library for COBOL apps. Test from outside, with the tool you like. With Node:

```js
// tests/app.mjs: node tests/app.mjs
import assert from 'node:assert';
import { spawn } from 'node:child_process';

const base = 'http://127.0.0.1:8099';
const server = spawn('lyncb', ['serve', '.', '--port', '8099'], { stdio: 'ignore' });
try {
  for (let i = 0; i < 100; i++) {
    if (await fetch(`${base}/_lyn/health`).then(r => r.ok, () => false)) break;
    await new Promise(r => setTimeout(r, 100));
  }

  const page = await fetch(`${base}/`);
  assert.equal(page.status, 200);
  assert.match(await page.text(), /It works/);

  const order = await fetch(`${base}/_lyn/rpc`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', 'X-Lyn-Rpc': '1' },
    body: JSON.stringify({ fn: 'ORDER-TICKETS', args: [3] }),
  });
  assert.deepEqual(await order.json(), { ok: true, result: 'Ordered: 3 tickets' });
  console.log('ok');
} finally { server.kill(); }
```

This one passes in a new app made with `lyncb new`. It goes with the page that `lyncb new` made: change it when you change that.

- Give the tests a database of their own: a copy of the app with `"database": ":memory:"` in `lyn.json`.
- A wrong answer for a function: `{"ok": false, "error": "..."}`, with the status of `@Auth` (401, 403), `@RateLimit` (429)
  or `LYN-RPC-THROW` (400).
- For clicks, use a browser tool such as Playwright.

## In GitHub Actions

```yaml
- run: sudo apt-get update && sudo apt-get install -y gnucobol3 libsqlite3-dev build-essential
- run: git clone --depth 1 -b v0.4.0 https://github.com/lynjsx/lyn-cobol /tmp/lyn && make -C /tmp/lyn
- run: /tmp/lyn/bin/lyncb check .
```
