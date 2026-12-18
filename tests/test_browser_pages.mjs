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

    await page.go(`${base}/_lyn/admin`);
    const view = async label => { await page.js(`[...document.querySelectorAll('section')].find(x => x.querySelector('h3')?.innerText === '${label}').querySelector('button').click()`); const at = `[...document.querySelectorAll('section')].find(x => x.querySelector('h3')?.innerText === '${label}').querySelector('.out')`; await page.until(`${at}.children.length > 0`, label); return page.js(`${at}.innerHTML`); };
    same(await view('Table'), '<table><thead><tr><th>name</th><th>n</th><th>x</th></tr></thead><tbody><tr><td>&lt;b&gt;Ann&lt;/b&gt;</td><td>1</td><td></td></tr><tr><td>Bob</td><td></td><td></td></tr></tbody></table>', 'table, with markup as text');
    same(await view('Stats'), '<div class="grid"><div class="card"><div>members</div><strong>7</strong></div><div class="card"><div>open</div><strong>0</strong></div></div>', 'stats');
    same(await view('Kv'), '<table><tr><th>a</th><td>b</td></tr></table>', 'kv');
    check(/width: 50%[^]*width: 100%/.test(await view('Chart')), 'chart');
    check((await view('Cards')).split('class="card"').length === 3, 'cards');
    same(await view('Timeline'), '<ol><li>9:00 · open</li></ol>', 'timeline');
    same(await view('Json'), '<pre>{\n  "a": [\n    1\n  ]\n}</pre>', 'json');
    same(await view('Markdown'), '<pre># Title</pre>', 'markdown');
    check(/<iframe sandbox=""/.test(await view('Html')) && await page.js('document.title') !== '1', 'html, apart from the page');
    same(await view('Empty'), '<p>Nothing here</p>', 'an empty table');
    same(await view('Broken'), '<p>No access &lt;i&gt;here&lt;/i&gt;</p>', 'an error');
    same(page.errors.filter(e => !/sandbox/.test(e)), [], 'no errors in the browser');
  } finally { await browser.close(); between.close(); await s.stop(); }
}
done('Browser pages');
