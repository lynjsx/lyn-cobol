// Pages in a real browser: going from page to page while developing, and the Admin Console.
// node tests/test_browser_pages.mjs
import net from 'node:net';
import { app, chrome, check, done, program, same, serve, sleep } from './lib.mjs';

const PORT = Number(process.env.LYN_TEST_PORT || 4990);
const PAGES = ['One', 'Two', 'Three', 'Four', 'Five', 'Six', 'Seven', 'Eight', 'Nine'];
const answers = (name, above, json) => program(name, '       01 WS-N               PIC 9.', `           CALL "LYN-RPC-RETURN-JSON" USING "${json.replaceAll('"', '""')}"\n           GOBACK.`, above);
const dir = app('browser-pages', {
  ...Object.fromEntries(PAGES.map(n => [`src/pages/${n}.lyncb`, program(n, '       01 WS-A               PIC X(20)   VALUE "none" IS STATE.', '           RETURN ( <main><p>{WS-A}</p><button onClick={CALL "hello" GIVING WS-A}>ask</button></main> ).')])),
  'src/api.lyncb': [
    program('hello', '       01 WS-N               PIC 9.', '           CALL "LYN-RPC-RETURN-TEXT" USING "hello"\n           GOBACK.', '*> @Public\n'),
    answers('a-table', '*> @Admin(label="Table", renderer="table", group="One")\n', '[{"name":"<b>Ann</b>","n":1},{"name":"Bob","x":null}]'),
    answers('a-stats', '*> @Admin(label="Stats", renderer="stats", group="One")\n', '{"members":7,"open":0}'),
    answers('a-kv', '*> @Admin(label="Kv", renderer="kv", group="One")\n', '{"a":"b"}'),
    answers('a-chart', '*> @Admin(label="Chart", renderer="chart", group="Two")\n', '[{"label":"Mon","value":5},{"label":"Tue","value":10}]'),
    answers('a-cards', '*> @Admin(label="Cards", renderer="cards", group="Two")\n', '[{"a":1},{"a":2}]'),
    answers('a-timeline', '*> @Admin(label="Timeline", renderer="timeline", group="Two")\n', '[{"at":"9:00","what":"open"}]'),
    answers('a-json', '*> @Admin(label="Json", renderer="json", group="Two")\n', '{"a":[1]}'),
    answers('a-markdown', '*> @Admin(label="Markdown", renderer="markdown", group="Two")\n', '"# Title"'),
    answers('a-html', '*> @Admin(label="Html", renderer="html", group="Two")\n', '"<b>x</b><script>parent.document.title=1</script>"'),
    answers('a-empty', '*> @Admin(label="Empty", renderer="table", group="Two")\n', '[]'),
    program('a-broken', '       01 WS-N               PIC 9.', '           CALL "LYN-RPC-THROW" USING "No access <i>here</i>"\n           GOBACK.', '*> @Admin(label="Broken", renderer="table", group="Two")\n'),
  ].join('\n'),
});

// Stands between the browser and the server and counts the reload streams that are open
const streams = new Set();
const between = net.createServer(c => {
  const to = net.connect(PORT, '127.0.0.1');
  c.on('data', d => { if (String(d).startsWith('GET /_lyn/hmr')) streams.add(c); });
  for (const [a, b] of [[c, to], [to, c]]) { a.on('error', () => {}); a.on('close', () => { streams.delete(c); b.destroy(); }); }
  c.pipe(to); to.pipe(c);
});
const browser = await chrome(PORT + 5);
if (!browser) console.log('  no Chrome on this computer: skipped');
else {
  const s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
  await new Promise(r => between.listen(PORT + 1, '127.0.0.1', r));
  const base = `http://127.0.0.1:${PORT + 1}`;
  try {
    const page = await browser.page();
    // Chrome opens six connections to a site. A page that stays in its memory for "back" must not keep one.
    let most = 0;
    for (const n of PAGES) { await page.go(`${base}/${n.toLowerCase()}`); await page.until('__lyn.hmrMode() === "push"', 'the page listens for changes'); for (let i = 0; i < 80 && streams.size !== 1; i++) await sleep(25); most = Math.max(most, streams.size); }
    same(most, 1, 'one reload stream is open, however many pages were visited');
    await page.js(`document.querySelector('button').click()`);
    await page.until(`document.querySelector('p').innerText === 'hello'`, 'a server call after nine pages');
    check(true, 'a server call is answered after nine pages');
    await page.js('history.back()');
    await sleep(300);
    await page.js(`document.querySelector('button').click()`);
    await page.until(`document.querySelector('p').innerText === 'hello'`, 'and after "back"');
    same([await page.js('location.pathname'), await page.js('__lyn.hmrMode()')], ['/eight', 'push'], '"back" shows the page before, and it listens again');

    // The Admin Console: the page every port shares (no accounts here, so it is open to this computer)
    await page.go(`${base}/_lyn/admin`);
    await page.until('typeof schema === "object" && schema !== null && Array.isArray(schema.items) && schema.items.length === 11', 'the console loads its schema');
    same(await page.js(`[...document.querySelectorAll('.top-nav')].map(b => b.dataset.tab).join(',')`), 'overview,one,two,rbac,docs', 'tabs: the overview, both groups, Access Control and Docs');
    const card = name => `document.getElementById('card-wrap-' + cssId('admin_rpc:${name}'))`;
    const shows = async (name, text) => { await page.until(`(${card(name)}?.innerText || '').includes(${JSON.stringify(text)})`, `${name} shows ${text}`); return page.js(`${card(name)}.innerHTML`); };
    const run = name => page.js(`${card(name)}.querySelector('form button[type=submit]').click()`);
    await page.js(`switchTab('one')`);
    const table = await shows('a-table', 'Bob');
    check(/&lt;b&gt;Ann&lt;\/b&gt;/.test(table) && !/<b>Ann/.test(table), 'table, with markup as text', table.slice(0, 300));
    await shows('a-stats', '7');
    check((await page.js(`${card('a-stats')}.innerText`)).includes('Members'), 'stats');
    await page.until(`${card('a-kv')}?.querySelector('td')?.innerText === 'b'`, 'kv');
    check(true, 'kv');
    await page.js(`switchTab('two')`);
    await page.until(`${card('a-chart')}?.querySelectorAll('.bar-row').length === 2`, 'chart');
    check(true, 'chart');
    await shows('a-cards', '2');
    await shows('a-timeline', 'open');
    await shows('a-empty', '0 rows');
    const broken = await shows('a-broken', 'No access <i>here</i>');
    check(!/<i>here/.test(broken), 'an error, as text', broken.slice(0, 300));
    for (const [name, text] of [['a-json', '"a"'], ['a-markdown', '# Title'], ['a-html', '<script>']]) { await run(name); await shows(name, text); }
    check(!(await page.js(`!!${card('a-html')}.querySelector('script, iframe')`)) && await page.js('document.title') !== '1', 'html returned by a program stays text');
    await page.js(`switchTab('docs', 'quickstart')`);
    await page.until(`document.getElementById('admin-main').innerText.includes('IDENTIFICATION DIVISION')`, 'the docs, in COBOL');
    check(true, 'the docs, in COBOL');
    await page.js(`switchTab('rbac', 'roles')`);
    await page.until(`document.getElementById('admin-main').innerText.includes('Roles')`, 'Access Control');
    check(true, 'Access Control');
    same(page.errors, [], 'no errors in the browser');
  } finally { await browser.close(); between.close(); await s.stop(); }
}
done('Browser pages');
