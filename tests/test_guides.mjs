// What the guides promise happens: all their programs stand in one app, and that app is asked and clicked.
// node tests/test_guides.mjs
import fs from 'node:fs';
import path from 'node:path';
import { ROOT, app, ask, check, chrome, done, rpc, run, same, serve, sleep, ports } from './lib.mjs';

const PORT = await ports();
const read = f => fs.readFileSync(path.join(ROOT, 'docs', f), 'utf8');
const files = { '.env': 'LYN_JOBS=on\n' };
let n = 0;
for (const f of fs.readdirSync(path.join(ROOT, 'docs')).sort())
  for (const [, kit, code] of read(f).matchAll(/```cobol( kit)?\n([^]*?)```/g)) {
    const named = code.match(/^\*> (ui\/\S+\.lyncb)\n/)?.[1], route = code.includes('*> @Route');
    files[named || `ui/${route ? 'pages' : 'guides'}/${f.slice(0, -3)}-${++n}.lyncb`] = code;
  }
const show = { Order: 'TeaOrder', Tips: 'TipJar', Search: 'TeaSearch', Loan: 'LoanCheck', Basket: 'BasketPage', Packs: 'PackCounter', Join: 'JoinForm', Bench: 'Workbench', Price: 'PriceTag', Panels: 'PanelPage', Stocks: 'Stock', ReportsPage: 'Reports', TicketsPage: 'Tickets', CounterPage: 'Counter' };
for (const [p, c] of Object.entries(show)) files[`ui/pages/${p}.lyncb`] = `       IDENTIFICATION DIVISION.\n       PROGRAM-ID. ${p}.\n       PROCEDURE DIVISION.\n           RETURN ( <main id="here"><${c} /></main> ).\n       END PROGRAM ${p}.\n`;
files['ui/pages/Index.lyncb'] = '       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       PROCEDURE DIVISION.\n           RETURN ( <h1>Guides</h1> ).\n       END PROGRAM Index.\n';
files['public/style.css'] = 'body{margin:0}';
const dir = app('guides', files, { database: 'database/app.sqlite', auth: { table: 'users' } });
for (const c of ['Card', 'DataTable', 'Toast']) await run(['ui:add', c, dir]);

const compiled = await run(['check', dir]);
check(compiled.code === 0, 'all programs of the guides compile together', compiled.out);

const json = (url, method = 'GET', data, cookie = '') => ask(s, url, { method, headers: { ...(data ? { 'Content-Type': 'application/json' } : {}), ...(cookie ? { Cookie: cookie } : {}) }, body: data && JSON.stringify(data) });
let s, browser;
try {
  s = await serve(dir, PORT);
  const text = async (url, o) => (await ask(s, url, o)).text;

  // pages.md
  check(/<h1>mug<\/h1>/.test(await text('/teas/mug')) && /Good tea/.test(await text('/teas/mug')), 'a part of the address, and the default');
  check(/Wash by hand/.test(await text('/teas/mug?tab=care')), 'a value of the query');
  check(/1999, page 2, up to 1250 cents/.test((await text('/archive/1999?page=2&max=12.50')).replace(/<!--.*?-->/g, '')), 'numbers of the address');
  const gone = await ask(s, '/archive/1900');
  check(gone.status === 404 && /Nothing here/.test(gone.text), 'LYN-PAGE-NOT-FOUND', gone.text);
  check((await ask(s, '/nowhere')).status === 404, 'an unknown address');
  const home = await text('/');
  check(/<nav>/.test(home) && /rel="icon" href="\/icon.svg"/.test(home) && /style\.css/.test(home) && /aria-current="page"/.test(home), 'the layout', home);
  check(!/<nav>/.test(await text('/receipt')), '@NoLayout');
  const old = await ask(s, '/old-address');
  same([old.status, old.headers.location], [302, '/about'], 'a redirect');
  same([(await ask(s, '/accounts')).status, (await ask(s, '/accounts')).headers.location], [302, '/login'], 'a guest goes to the sign-in page');

  // forms.md
  const form = (url, body, headers = {}) => ask(s, url, { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded', ...headers }, body });
  same((await form('/contact/send', 'email=a%40b.co&text=hi')).headers.location, '/about', 'a form without JavaScript');
  same((await form('/contact/send', 'email=')).status, 422, 'and one that is empty');
  same((await form('/contact/send', 'email=a&text=b', { Origin: 'https://elsewhere.example' })).status, 403, 'a post from another site');
  same((await rpc(s, 'placeTeaOrder', ['Ann', 2])).json, { ok: true, result: 'Thank you, Ann' }, 'placeTeaOrder');
  same((await rpc(s, 'placeTeaOrder', ['Ann', 99])).json, { ok: false, error: 'A name, please, and 1 to 20 packs' }, 'and its error');

  // server-functions.md
  same([(await rpc(s, 'checkLoan', [6000])).json.result, (await rpc(s, 'checkLoan', [1000])).json.result], ['This loan needs a co-maker', 'No co-maker needed'], 'checkLoan');
  check((await rpc(s, 'checkLoan', ['x'])).status >= 400, 'a value of another type');
  same((await rpc(s, 'searchTeas', ['en'])).json.result, [{ sku: 'sencha', name: 'Sencha' }], 'searchTeas');
  same((await rpc(s, 'searchTeas', [''])).json.error, 'Type a word first', 'LYN-RPC-THROW');
  same((await rpc(s, 'removeMyNote', [1])).status, 404, 'a function that no event calls');

  // endpoints.md
  same((await json('/api/teas/mug')).json, { sku: 'mug', name: 'Mug', price: 12 }, 'an endpoint');
  same((await json('/api/teas/none')).status, 404, 'LYN-RES-JSON-STATUS');
  same((await json('/api/teas/mug', 'DELETE')).status, 405, 'another method');
  same((await json('/api/teas', 'POST', { sku: 'rooibos', name: 'Rooibos "Red"' })).status, 201, 'a JSON body');
  same((await json('/api/teas/rooibos')).json.name, 'Rooibos "Red"', 'was stored as it is');
  same((await json('/api/teas', 'POST', { sku: 'x' })).status, 422, 'a missing field');
  same([(await json('/api/teas/rooibos', 'PATCH', { name: 'Red bush' })).status, (await json('/api/teas/rooibos')).json.name, (await json('/api/teas/none', 'PATCH', { name: 'x' })).status], [200, 'Red bush', 404], 'a change');
  const csv = await ask(s, '/api/teas.csv');
  check(/attachment; filename="teas.csv"/.test(csv.headers['content-disposition']) && /^sku,name,price/.test(csv.text), 'a download', csv.text);
  same((await json('/_lyn/health')).json, { ok: true }, 'health');

  // database.md
  check(/4 teas/.test((await text('/teas')).replace(/<!--.*?-->/g, '')) && /\$12\.00/.test(await text('/teas')), 'rows on a page');
  same((await json('/api/cheap?max=4')).json.map(t => t.sku), ['rooibos', 'assam'], 'values in SQL');
  same((await json('/api/stock-report')).json, { stock: 40 }, 'row by row');
  same((await json('/api/buy/mug', 'POST')).json, { ok: true }, 'a transaction');
  same((await json('/api/stock-report')).json, { stock: 39 }, 'that was kept');
  for (let i = 0; i < 9; i++) await json('/api/buy/mug', 'POST');
  same((await json('/api/buy/mug', 'POST')).status, 409, 'RETURN-CODE is the number of rows');
  same((await json('/api/buy/none', 'POST')).status, 409, 'and 0 when there is none');

  // json-dates-money.md
  const want = name => JSON.parse(read('json-dates-money.md').split('```json\n')[1].split('```')[0]);
  same((await json('/api/order-example')).json, want(), 'the JSON in the guide');
  same((await json('/api/read-example')).json, { was: 'Mug', next: 8 }, 'reading JSON');
  const dates = (await json('/api/dates')).json;
  check(dates.due === '2027-01-13' && /^\d{4}-\d\d-\d\d$/.test(dates.today) && new Date(dates.monday).getUTCDay() === 1 && Math.abs(dates.now - Date.now() / 1000) < 60, 'dates', dates);
  check(/₱4\.50/.test(await text('/invoice')) && /42\.00/.test(await text('/invoice')), 'money', await text('/invoice'));
  const loan = (await json('/api/loan')).json;
  same([loan.monthlyPayment, loan.netProceeds], [2665.46, 29400], 'a loan');

  // validation.md
  same((await json('/api/members/check', 'POST', { name: 'A', email: 'a@b.co', age: '17' })).json, JSON.parse(read('validation.md').split('```json\n')[1].split('```')[0]), 'the errors in the guide');
  same((await json('/api/members/check', 'POST', { name: 'Ann', email: 'a@b.co' })).json, { ok: true }, 'no errors');
  same((await rpc(s, 'joinClub', ['nope'])).json.result, { email: ['Must be a valid email address.'] }, 'errors for a form');
  same((await rpc(s, 'joinClub', ['a@b.co'])).json.result, { joined: true }, 'and none');

  // auth.md
  same((await rpc(s, 'signIn', ['ann@example.com', 'wrong'])).json.error, 'Wrong email or password', 'a wrong password');
  same((await rpc(s, 'signIn', ['nobody@example.com', 'wrong'])).json.error, 'Wrong email or password', 'an unknown account');
  const ann = (await rpc(s, 'signIn', ['ann@example.com', 'correct horse'])).cookie;
  const me = (await ask(s, '/me', { headers: { Cookie: ann } })).text;
  check(/Hello, (<!--.*?-->)?Ann/.test(me) && /Reports/.test(me) && !/password/.test(me), 'signed in, with a permission', me);
  check(/removeMember|Remove member/.test((await ask(s, '/reportspage', { headers: { Cookie: ann } })).text), 'members.* covers members.remove');
  same((await ask(s, '/accounts', { headers: { Cookie: ann } })).status, 403, 'a wrong role');
  same([(await rpc(s, 'removeMember', [7])).status, (await rpc(s, 'removeMember', [7], ann)).json.result], [401, 'Removed'], '@Permission');
  let visitor = '';
  const visits = [];
  for (let i = 0; i < 5; i++) { const r = await ask(s, '/api/visits', { headers: visitor ? { Cookie: visitor } : {} }); visitor = r.cookie || visitor; visits.push(Number(r.text)); }
  same(visits, [1, 2, 3, 4, 1], 'the session');

  // queue-and-schedule.md, mail.md
  same((await json('/api/letters', 'POST')).status, 202, 'a job');
  await json('/api/welcome', 'POST', { email: 'ann@example.com' });
  let jobs = '';
  for (let i = 0; i < 60; i++) { jobs = (await ask(s, '/joblist', { headers: { Cookie: ann } })).text.replace(/<!--.*?-->/g, ''); if (/0 wait, 0 run/.test(jobs)) break; await sleep(250); }
  check(/write_letters: completed 100%/.test(jobs) && /welcome_mail: completed/.test(jobs), 'jobs were done', jobs);
  check(/Hello Ann,[^]*Glad you/.test(fs.readFileSync(path.join(dir, '.lyn-cache/mail.log'), 'utf8')), '.lyn-cache/mail.log');
  check(/SWEEP-NOTES/.test((await run(['schedule:list', dir])).out), 'schedule:list');

  // cache.md, storage.md
  const before = (await json('/api/tea-stats')).text;
  await json('/api/teas', 'POST', { sku: 'late', name: 'Late' });
  same((await json('/api/tea-stats')).text, before, 'the cache');
  const url = (await json('/api/teas/export', 'POST')).json.url;
  check(/^sku,name/.test(await text(url)), 'a signed address', url);
  same((await ask(s, url.replace(/sig=.{6}/, 'sig=000000'))).status, 403, 'a changed one');
  same([await text('/api/terms'), await text('/api/terms')], ['Pay within 14 days.', 'Pay within 14 days.'], 'a file');
  check(fs.existsSync(path.join(dir, 'storage/terms.txt')), 'is in storage/');

  // admin.md, components.md, browser-code.md
  // the app has accounts: the console is for an administrator (Ann for a moment), here by the quick sign-in of development
  const role = r => run(['-batch', path.join(dir, 'database/app.sqlite'), '.timeout 5000', `UPDATE users SET role='${r}' WHERE email='ann@example.com'`], { bin: 'sqlite3' });
  await role('admin');
  const login = JSON.parse(/const LOGIN = (.*);/.exec((await ask(s, '/_lyn/admin')).text)[1]);
  const picked = await ask(s, '/_lyn/admin/api/dev-login', { method: 'POST', headers: { 'X-Lyn-Admin': '1', 'Content-Type': 'application/json' }, body: JSON.stringify({ id: login.devAccounts[0]?.id }) });
  const stats = await ask(s, '/_lyn/admin/api/schema', { headers: { 'X-Lyn-Admin': '1', Cookie: picked.cookie } });
  await role('staff');
  check(stats.status === 200 && /Today/.test(stats.text) && /Stock/.test(stats.text), 'the Admin Console lists them', stats.text.slice(0, 300));
  const panels = (await text('/panels')).replace(/<!--.*?-->/g, '');
  check(/class="panel level-2"><h2>People/.test(panels) && /1\. Ann/.test(panels) && /Untitled/.test(panels), 'values from the tag, and children', panels);
  const price = await text('/price');
  check(/100/.test(price) && !/BOUGHT|bought/i.test(price) && !/\b70\b/.test(price), 'a field of the server only is not sent', price);
  check(/>Assam</.test(await text('/stocks')) || /Assam/.test(await text('/stocks')), 'components of the kit');

  browser = await chrome(PORT + 5);
  if (!browser) console.log('  no Chrome on this computer: nothing was clicked');
  else {
    const page = await browser.page();
    const click = label => page.js(`[...document.querySelectorAll('button')].find(b => b.innerText.trim() === ${JSON.stringify(label)}).click()`);
    const type = (sel, v) => page.js(`(e => { e.value = ${JSON.stringify(v)}; e.dispatchEvent(new Event('input', { bubbles: true })); })(document.querySelector(${JSON.stringify(sel)}))`);
    const sees = t => page.until(`document.body.innerText.includes(${JSON.stringify(t)})`, `the page shows "${t}"`).then(() => check(true, t), e => check(false, e.message));
    const open = p => page.go(s.base + p);
    await open('/order'); await type('input[type=text]', 'Ann'); await sees('Order 1, size M');
    await page.js(`document.querySelector('form button').click()`); await sees('Thank you, Ann');
    await page.js(`document.querySelector('input[type=checkbox]').click()`); await page.until(`document.querySelector('textarea')`, 'a checkbox shows the note');
    await open('/search'); await click('Search'); await sees('Type a word first');
    await type('input', 'sen'); await click('Search'); await sees('Sencha');
    await open('/loan'); for (let i = 0; i < 4; i++) await click('More'); await click('Ask'); await sees('This loan needs a co-maker'); await click('Change'); await sees('5000 to borrow');
    await open('/basket'); await sees('Empty'); await click('Add to basket'); await sees('1 in the basket');
    await page.js(`window.stays = 1; document.querySelector('nav a[href="/"]').click()`); await sees('Guides'); await page.js('history.back()'); await sees('1 in the basket'); same(await page.js('window.stays'), 1, 'a link inside the app keeps the page open, and the context');
    await open('/tips'); await click('Give 2.5'); await sees('Thank you for $2.50');
    await open('/packs'); await click('+'); await click('+'); await sees('2 packs');
    await open('/join'); await type('input', 'x'); await click('Join'); await sees('Must be a valid email address.'); await type('input', 'a@b.co'); await click('Join'); await sees('Welcome!');
    await open('/bench'); await click('Add'); await click('Grow'); await click('Double'); await click('Open'); await sees('18 1 a'); await click('Label'); await sees('Number 018'); await click('Finish'); await sees('18 1 z'); await click('Start over'); await sees('18 1 a');
    await open('/stocks'); await click('Save'); await sees('Saved'); await type('input', 'sen'); await page.until(`document.querySelectorAll('tbody tr').length === 1`, 'the search of DataTable');
    await open('/scoreboard'); await sees('0'); await json('/api/score', 'POST', { points: 42 }); await sees('42');
    await open('/login'); await type('input[type=email]', 'ann@example.com'); await type('input[type=password]', 'correct horse'); await click('Sign in'); await sees('Hello, Ann'); await click('Sign out'); await page.until(`location.pathname === '/login'`, 'signed out');
    same(page.errors, [], 'no errors in the browser');
  }

  // testing.md: its own script, in a new app
  const fresh = path.join(ROOT, 'build/tmp/guides-new');
  fs.rmSync(fresh, { recursive: true, force: true });
  await run(['new', fresh]);
  fs.mkdirSync(path.join(fresh, 'tests'));
  fs.writeFileSync(path.join(fresh, 'tests/app.mjs'), read('testing.md').split('```js\n')[1].split('```')[0]);
  const own = await run(['tests/app.mjs'], { bin: process.execPath, cwd: fresh, env: { PATH: `${path.dirname(process.env.LYNCB || path.join(ROOT, 'bin/lyncb'))}:${process.env.PATH}` } });
  same([own.code, own.out.trim()], [0, 'ok'], 'the test in testing.md');
  // getting-started.md and the README: their programs in that app, as the texts say, beside what it has
  const first = (text, file) => fs.writeFileSync(path.join(fresh, file), text.split('```cobol\n')[1].split('```')[0]);
  first(read('getting-started.md'), 'ui/pages/Product.lyncb');
  first(fs.readFileSync(path.join(ROOT, 'README.md'), 'utf8'), 'ui/pages/Tickets.lyncb');
  const pasted = await serve(fresh, PORT + 2);
  try {
    same([(await ask(pasted, '/')).status, (await ask(pasted, '/products/none')).status, (await ask(pasted, '/tickets')).status, (await rpc(pasted, 'orderTickets', [3])).json?.result], [200, 404, 200, 'Ordered'], 'the first pages of the guide and the README in a new app');
  } finally { await pasted.stop(); }
  check(!/left empty|rror:/.test(s.log), 'the server has nothing to say', s.log);
} finally {
  await browser?.close();
  await s?.stop();
}
done('Guides');
