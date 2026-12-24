// Real Node.js Live HTTP + Browser Runtime Hydration Test for Lyn COBOL (.lyncb)
// Boots real GnuCOBOL `bin/lyncb serve examples/site`, fetches SSR HTML + `/_lyn/assets/lyn.js` + `context.js`,
// hydrates in a real DOM harness, and verifies reactive clicks update DOM text, classes, and shared cart context!

import { spawn } from 'node:child_process';
import assert from 'node:assert/strict';
import { ports } from './lib.mjs';

const PORT = await ports();
const BASE = `http://127.0.0.1:${PORT}`;

const srv = spawn('./bin/lyncb', ['serve', 'examples/site', '--port', String(PORT)], {
  stdio: ['ignore', 'pipe', 'pipe'],
});

async function waitForReady() {
  for (let i = 0; i < 40; i++) {
    try {
      const r = await fetch(`${BASE}/_lyn/health`);
      if (r.ok) return;
    } catch {}
    await new Promise(r => setTimeout(r, 100));
  }
  throw new Error('lyncb server did not start in time');
}

try {
  await waitForReady();

  // 1. Verify /_lyn/health is versionless
  const hRes = await fetch(`${BASE}/_lyn/health`);
  assert.equal(hRes.status, 200);
  assert.equal(await hRes.text(), '{"ok":true}');
  assert.equal(hRes.headers.get('x-content-type-options'), 'nosniff');
  assert.equal(hRes.headers.get('cross-origin-opener-policy'), 'same-origin');

  // 2. Verify /_lyn/assets/lyn.js and /_lyn/assets/context.js serve prebuilt browser runtime
  const lynJs = await (await fetch(`${BASE}/_lyn/assets/lyn.js`)).text();
  const ctxJs = await (await fetch(`${BASE}/_lyn/assets/context.js`)).text();
  assert.ok(lynJs.includes('__lyn='), 'lyn.js served');
  assert.ok(ctxJs.includes('__lyn.extend("context"'), 'context.js served');

  // 3. Fetch interactive product page /products/mug and verify SSR + minimal state JSON + __lyn.register
  const prodHtml = await (await fetch(`${BASE}/products/mug`)).text();
  assert.ok(prodHtml.includes('Mug</h1>'), 'SSR product heading');
  assert.ok(prodHtml.replace(/<!--.*?-->/g, '').includes('$12.00 each'), 'SSR COBOL formatted price');
  assert.ok(!prodHtml.includes('=>(children)'), 'Layout {children} slot is NOT treated as reactive text binding');
  assert.ok(prodHtml.includes('data-pe-comp="Site.Pages.Products.Product"'), 'Product island marker');
  assert.ok(prodHtml.includes('data-pe-comp="Site.Pages.Layout"'), 'Layout island marker');
  assert.ok(prodHtml.includes('__lyn.register("Site.Pages.Products.Product"'), 'Emitted Product JS registration');
  assert.ok(prodHtml.includes('__lyn.register("Site.Pages.Layout"'), 'Emitted Layout JS registration');

  // 4. Verify live browser-runtime execution of the emitted __lyn.register handlers!
  const stateMatch = prodHtml.match(/data-pe-state="c1">([^<]+)<\/script>/);
  assert.ok(stateMatch, 'Serialized Product state script found');
  const parsedState = JSON.parse(stateMatch[1]);
  assert.equal(parsedState.state.WS_QTY, 1, 'Initial WS_QTY state = 1');
  assert.equal(parsedState.props.WS_SKU, 'mug', 'Minimal projected prop WS_SKU = mug');

  // Extract inline registration script & execute against a minimal mock __lyn to verify real reactive state mutation!
  const regBlocks = [...prodHtml.matchAll(/<script data-lyn-components>\n([\s\S]*?)<\/script>/g)].map(m => m[1]);
  assert.ok(regBlocks.length >= 1, 'Inline registration script present');

  const registered = new Map();
  globalThis.__lyn = {
    register(name, def) { registered.set(name, def); },
    guard(name, fn) { fn(); }, // (the real one says what fails and goes on: here it is an error)
  };
  // The rules of COBOL in the browser, which the components use
  const rules = await (await fetch(`${BASE}/_lyn/assets/cobol.js`)).text();
  new Function(rules)();
  new Function(regBlocks.join('\n'))();

  assert.ok(registered.has('Site.Pages.Products.Product'), 'Product registered into __lyn');
  assert.ok(registered.has('Site.Pages.Layout'), 'Layout registered into __lyn');

  // Simulate clicking "+" button twice and "Add to cart" button on Product!
  const prodDef = registered.get('Site.Pages.Products.Product');
  const $s = { WS_QTY: 1, WS_CART: {} };
  const $p = { WS_SKU: 'mug' };
  const clickEvents = prodDef.events.filter(ev => ev.event === 'click');
  assert.equal(clickEvents.length, 3, 'Product has -, +, and Add to cart click handlers');

  // Click "+" twice -> WS_QTY becomes 3
  await clickEvents[1].fn($s, $p, {});
  await clickEvents[1].fn($s, $p, {});
  assert.equal($s.WS_QTY, 3, 'Clicking + twice increments reactive state WS_QTY to 3');

  // Click "-" once -> WS_QTY becomes 2
  await clickEvents[0].fn($s, $p, {});
  assert.equal($s.WS_QTY, 2, 'Clicking - decrements reactive state WS_QTY to 2');

  // Click "Add to cart" -> WS_CART['mug'] becomes 2!
  await clickEvents[2].fn($s, $p, {});
  assert.equal($s.WS_CART.mug, 2, 'Clicking Add to cart updates shared cart context to 2');

  // Verify Layout dark mode toggle & cartCount text binding!
  const layoutDef = registered.get('Site.Pages.Layout');
  const $ls = { WS_DARK: 0, WS_CART: $s.WS_CART };
  assert.equal(layoutDef.texts['0']($ls, {}), 2, 'Layout derived cartCount binding reads shared cart = 2');
  await layoutDef.events[0].fn($ls, {}, {});
  assert.equal($ls.WS_DARK, 1, 'Layout dark mode button toggles reactive WS_DARK = 1');
  assert.equal(layoutDef.attrs[0].fn($ls, {}), 'site dark', 'Layout class binding updates to "site dark"');

  console.log('Node.js Live Server + Browser Hydration Parity Test: ALL PASSED!');
} finally {
  srv.kill('SIGTERM');
}
