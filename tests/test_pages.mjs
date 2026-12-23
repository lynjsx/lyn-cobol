// Studio's and the Admin Console's pages, used as a person does: the cases are in tests/pages, which run the pages with what
// this port really answers about an app that has something in every section. All of them run in the small DOM of dom.js, those of
// activity.js once more in jsdom (`npm ci --ignore-scripts` in tests/pages), which reads and writes HTML as browsers do.
//   node tests/test_pages.mjs
import fs from 'node:fs';
import http from 'node:http';
import { createRequire } from 'node:module';
import path from 'node:path';
import { ROOT, app, ask, check, done, hub, program, rpc, run, same, serve, sleep, ports } from './lib.mjs';

const PORT = await ports(), TMP = path.join(ROOT, 'build/tmp');
const COMMIT = 'a1b2c3d4'.repeat(5), LIBRARY = 'components/Feedback/StatusBadge/', REPO = 'lynjsx/cobol-components';
const RAW = `https://raw.githubusercontent.com/${REPO}/${COMMIT}/`;
const none = '       01 WS-N               PIC 9(6)    VALUE 0.', back = '\n           GOBACK.', USE = '*> @Use("Shop.Components.Card")\n';
const label = '       01 WS-LABEL           PIC X(40)   VALUE SPACES.';
const github = hub('pages');
github.tell({
  [`https://api.github.com/repos/${REPO}/commits/main`]: [200, JSON.stringify({ sha: COMMIT })],
  [`${RAW}registry.json`]: [200, JSON.stringify({ components: [{ name: 'StatusBadge', version: '1.1.0', category: 'Feedback', author: 'Jane Dev', website: 'https://janedev.example', contributedAt: '2026-12-10', description: 'A small pill', tags: ['badge', 'status'],
    file: `${LIBRARY}component/StatusBadge.lyncb`, demo: `${LIBRARY}demo/Demo.lyncb`, docs: `${LIBRARY}docs/README.md`, faq: `${LIBRARY}faq/FAQ.md`, image: `${LIBRARY}preview.png` }] })],
  [`${RAW}${LIBRARY}component/StatusBadge.lyncb`]: [200, program('StatusBadge', label, '           CALL "LYN-PROP-GET" USING "label" WS-LABEL\n           RETURN ( <span>{WS-LABEL}</span> ).')],
  [`${RAW}${LIBRARY}demo/Demo.lyncb`]: [200, program('Demo', none, '           RETURN ( <StatusBadge label="Online" /> ).')],
  [`${RAW}${LIBRARY}docs/README.md`]: [200, '# StatusBadge\n\nA **pill**.\n'],
  [`${RAW}${LIBRARY}faq/FAQ.md`]: [200, '## Why?\n\nBecause.\n'],
});
const dir = app('pages', {
  '.env': 'APP_NAME=Shop\nAPP_KEY=0123456789abcdef0123456789abcdef\nCACHE_DRIVER=file\nMAIL_FROM=Shop <shop@example.com>\n',
  'ui/pages/Layout.lyncb': program('Layout', '       01 WS-CART            PIC 9(4)    VALUE 0 IS CONTEXT "cart".', '           RETURN ( <main><span>{WS-CART}</span>{children}</main> ).'),
  'ui/pages/Index.lyncb': USE + [
    program('Index', '       01 WS-CART            PIC 9(4)    VALUE 0 IS CONTEXT "cart".\n       01 WS-LEFT            PIC 9(4)    VALUE 1 IS STATE.\n       01 WS-SAVED           PIC X(20)   VALUE SPACES IS STATE.', '           RETURN ( <section><Card title="Cart"><button onClick={ADD 1 TO WS-CART}>Add {WS-LEFT}</button><button onClick={CALL "save_card" USING "x" WS-LEFT GIVING WS-SAVED}>{WS-SAVED}</button></Card></section> ).'),
    program('save_card', '       01 WS-TITLE           PIC X(40)   VALUE SPACES.', `           CALL "LYN-RPC-ARG-STR" USING 1 WS-TITLE\n           CALL "LYN-RPC-RETURN-TEXT" USING WS-TITLE${back}`, '*> @Public\n*> @Admin(title="Save a card", type="action", group="Cards", confirm="Sure?", danger="true")\n*> @Params(title: string, copies: int)\n'),
  ].join('\n'),
  'ui/components/Card.lyncb': program('Card', '       01 WS-TITLE           PIC X(40)   VALUE SPACES.', '           CALL "LYN-PROP-GET" USING "title" WS-TITLE\n           RETURN ( <div permission="cards.view"><h2>{WS-TITLE}</h2>{children}</div> ).', '*> @Namespace("Shop.Components")\n'),
  'ui/api/Cards.lyncb': [
    program('CARDS', none, `           CALL "LYN-RES-JSON" USING '{"items":[{"id":1,"title":"One","n":5},{"id":2,"title":"Two","n":7}]}'${back}`, '*> @Endpoint(GET, "/api/cards")\n*> @Auth\n*> @Params(status: string)\n*> @Admin(title="All cards", type="table", group="Cards", columns="title, n", autoLoad="true")\n'),
    program('IMPORT-CARDS', none, `           CALL "LYN-RPC-RETURN-JSON" USING '{"imported":2}'${back}`, '*> @Admin(title="Import cards", type="import", group="Cards", columns="title, n")\n*> @Params(rows: array)\n'),
    program('CARD-NUMBERS', none, `           CALL "LYN-RPC-RETURN-JSON" USING '{"cards":2,"open":true}'${back}`, '*> @Admin(title="Numbers", type="stats", group="Reports", icon="chart", groupOrder=3)\n'),
    program('REBUILD', none, `           CALL "LYN-RPC-RETURN-JSON" USING '{"ok":true}'${back}`, '*> @Admin(title="Rebuild the index", type="action", group="Maintenance")\n'),
    program('CHARGE', none, `           CALL "LYN-RPC-RETURN-JSON" USING "1"${back}`, '*> @Service\n'),
  ].join('\n'),
  'ui/Work.lyncb': [
    program('CHANNELS', '       01 WS-N               BINARY-DOUBLE VALUE 0.', `           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT, password TEXT);"
           CALL "LYN-DB-SCALAR-INT" USING "SELECT COUNT(*) FROM users" "[]" WS-N
           IF WS-N = 0
               CALL "LYN-DB-EXEC-SCRIPT" USING
                   "INSERT INTO users VALUES (1,'Ada','ada@example.com','admin','x'), (2,'Bob','bob@example.com','editor','x'), (3,'Cy','cy@example.com','viewer','x');"
               CALL "LYN-PERM-GRANT-ROLE" USING "editors" "cards.view"
           END-IF
           CALL "LYN-LIVE-ALLOW" USING "orders" "public"
           CALL "LYN-LIVE-ALLOW" USING "orders:*" "public"${back}`, '*> @Init\n'),
    program('CLEAN-UP', none, `           CONTINUE${back}`, '*> @Scheduled("0 3 * * *")\n'),
    program('REPORT', none, `           CALL "LYN-RPC-THROW" USING "No space left"${back}`, '*> @Scheduled("0 0 31 2 *")\n'),
    program('ODD', none, `           CONTINUE${back}`, '*> @Scheduled("1 1 1 1 1")\n'),
    program('FAILS', none, `           CALL "LYN-RPC-THROW" USING "No paper"${back}`, '*> @Job("fails")\n'),
    program('COUNTS', '       01 WS-P               BINARY-LONG VALUE 50.', `           CALL "LYN-JOB-PROGRESS" USING WS-P "Half"${back}`, '*> @Job("counts")\n'),
    program('START', '       01 WS-ID              BINARY-DOUBLE VALUE 0.', `           CALL "LYN-QUEUE-PUSH" USING "fails" '{"n":1}' WS-ID
           CALL "LYN-QUEUE-PUSH" USING "counts" '{"n":2}' WS-ID
           CALL "LYN-QUEUE-PUSH" USING "waits" '{"n":3}' WS-ID
           CALL "LYN-DB-EXEC" USING "UPDATE lyn_jobs SET max_attempts = 1, available_at = available_at + CASE type WHEN 'waits' THEN 3600 ELSE 0 END" "[]"
           CALL "LYN-CACHE-SET" USING "cards.all" "[1,2]" 60
           CALL "LYN-CACHE-SET" USING "cards.kept" "[1]" 0${back}`, '*> @Endpoint(POST, "/api/start")\n'),
    program('TELL', '       01 WS-OK              BINARY-LONG VALUE 0.', `           CALL "LYN-LIVE-EMIT" USING "orders" '{"id":1,"note":"</script>"}'
           CALL "LYN-LIVE-EMIT" USING "job:17" "{}"
           CALL "LYN-MAIL-SEND" USING "Ann <ann@example.com>" "Your order" "It is on its way: https://shop.example/reset?token=abc" WS-OK${back}`, '*> @Endpoint(POST, "/api/tell")\n'),
    program('TELL-EVE', '       01 WS-OK              BINARY-LONG VALUE 0.', `           CALL "LYN-MAIL-SEND" USING "eve@example.com" " " "Hi" WS-OK${back}`, '*> @Endpoint(POST, "/api/tell-eve")\n'),
  ].join('\n'),
  'database/migrations/2026_01_01_000001_create_notes.sql': 'CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT);\n-- down\nDROP TABLE notes;\n',
}, { name: 'Shop', auth: { table: 'users' }, database: 'database/app.sqlite', admin: { groups: { Cards: { icon: 'tasks', order: 1, description: 'Every card' } } } });
const right = await run(['check', dir]);
if (!same(right.code, 0, 'the app of this test is right')) console.log(right.out);

const preview = async read => { for (const f of ['component/StatusBadge.lyncb', 'demo/Demo.lyncb', 'docs/README.md', 'faq/FAQ.md']) await read(`ui/remote/preview?file=${LIBRARY}${f}&repo=${REPO}&branch=${COMMIT}`); };

/** Every answer the pages read, by the address they ask (without the API's prefix) */
async function answers(restart) {
  const headers = { 'X-Lyn-Studio': '1', 'X-Lyn-Admin': '1', 'Content-Type': 'application/json', 'Sec-Fetch-Site': 'same-origin' };
  const send = async (url, body, cookie = '') => {
    const r = await ask(s, encodeURI(url), { headers: { ...headers, ...(cookie ? { Cookie: cookie } : {}) }, ...(body ? { method: 'POST', body: JSON.stringify(body) } : {}) });
    check(r.status === 200, `${url} answers`, `${r.status} ${r.text.slice(0, 300)}`);
    return r;
  };
  const studio = {}, admin = {}, read = async a => { studio[a] = (await send(`/_lyn/studio/api/${a}`)).json; };
  await send('/api/start', {});
  await send('/_lyn/studio/api/queue/work', {});
  const role = (await send('/_lyn/admin/api/dev-login', { id: 1 })).cookie;
  await send('/_lyn/admin/api/rbac/permissions', { key: 'cards.print', label: 'Print cards', group: 'Cards', description: 'On paper' }, role);
  const [{ id }] = (await send('/_lyn/admin/api/rbac', undefined, role)).json.roles;
  const editors = (await send('/_lyn/admin/api/rbac/roles', { id, name: 'Editors', description: 'Who edit', permissions: ['cards.view', 'cards.print'] }, role)).json.role;
  await send('/_lyn/admin/api/rbac/groups', { name: 'Desk', description: 'The desk', roleIds: [editors.id], memberIds: ['2'] }, role);
  await restart({ MAIL_DRIVER: 'none' });
  await send('/api/tell-eve', {}); // a mail that isn't sent
  await restart(); // the events of all this are gone
  await send('/api/tell', {});
  for (const id of ['0:CLEAN-UP', '1:REPORT']) await send('/_lyn/studio/api/schedules/run', { id });
  await ask(s, '/?q=1');
  await rpc(s, 'save_card', ['x', 1]);
  await ask(s, '/api/cards');
  for (const a of ['overview', 'routes', 'services', 'middlewares', 'impersonation', 'db/tables', 'db/rows?table=users&page=1', 'migrations', 'queue', 'live', 'schedules', 'mail', 'cache', 'ui/catalog', `ui/remote?repo=${REPO}&branch=main`]) await read(a);
  for (const m of studio.mail.messages) await read(`mail/message?id=${m.id}`);
  await preview(read);
  await read('profiler');
  const signed = await send('/_lyn/admin/api/dev-login', { id: 1 });
  admin['dev-login'] = signed.json;
  for (const a of ['schema', 'docs', 'rbac', 'rbac/inspect?userId=2&check=cards.view']) admin[a] = (await send(`/_lyn/admin/api/${a}`, undefined, signed.cookie)).json;
  // With a file that doesn't compile and one that uses a component there isn't; the server goes on with the app it has
  fs.writeFileSync(path.join(dir, 'ui/components/Broken.lyncb'), program('Broken', none, '           RETURN ( <div> ).'));
  fs.writeFileSync(path.join(dir, 'ui/components/Lost.lyncb'), program('Lost', none, '           RETURN ( <Missing title="x" /> ).'));
  for (const a of ['graph', 'diagnostics']) for (let i = 0; i < 50; i++) { try { await read(a); break; } catch { await new Promise(r => setTimeout(r, 100)); } }
  return { studio, admin };
}

let s;
const start = async (env = {}) => { s = await serve(dir, PORT, { env: { ...github.env, LYN_JOBS: 'off', ...env } }); };
await start();
const file = path.join(TMP, 'pages-answers.json');
try { fs.writeFileSync(file, JSON.stringify(await answers(async env => { await s.stop(); await start(env); }))); } finally { await s.stop(); }

// Each view that the features allow, opened with the answers: of the app above, and of one that has nothing
async function smoke(what, answersFile, least) {
  const r = await run([path.join(ROOT, 'tests/pages/smoke.js'), answersFile, path.join(ROOT, 'runtime/ui')], { bin: process.execPath, timeout: 300000 });
  const views = Number(/^(\d+) views, nothing wrong$/m.exec(r.out)?.[1]);
  check(r.code === 0 && views >= least, `${what}: every view opens, and nothing is wrong in it`, r.out.slice(0, 3000));
}
await smoke('an app with something everywhere', file, 80);
const bare = app('pages-nothing', { 'ui/pages/Index.lyncb': program('Index', none, '           RETURN ( <p>Hello</p> ).') }, { database: 'database/app.sqlite' });
s = await serve(bare, PORT, { env: { ...github.env, LYN_JOBS: 'off' } });
try {
  const headers = { 'X-Lyn-Studio': '1', 'X-Lyn-Admin': '1', 'Sec-Fetch-Site': 'same-origin' }, nothing = { studio: {}, admin: {} };
  const tables = async () => (await run(['-batch', path.join(bare, 'database/app.sqlite'), "SELECT type, name, sql FROM sqlite_master; SELECT 'roles', COUNT(*) FROM lyn_roles"], { bin: 'sqlite3' })).out;
  const before = await tables();
  for (const a of ['overview', 'routes', 'services', 'middlewares', 'impersonation', 'graph', 'db/tables', 'migrations', 'queue', 'live', 'schedules', 'mail', 'cache', 'ui/catalog', `ui/remote?repo=${REPO}&branch=main`, 'diagnostics', 'profiler']) nothing.studio[a] = (await ask(s, `/_lyn/studio/api/${a}`, { headers })).json;
  await preview(async a => { nothing.studio[a] = (await ask(s, encodeURI(`/_lyn/studio/api/${a}`), { headers })).json; });
  for (const t of nothing.studio['db/tables'].tables.filter(t => t.name !== 'lyn_sessions')) nothing.studio[`db/rows?table=${t.name}&page=1`] = (await ask(s, `/_lyn/studio/api/db/rows?table=${t.name}&page=1`, { headers })).json;
  for (const a of ['schema', 'docs', 'rbac']) nothing.admin[a] = (await ask(s, `/_lyn/admin/api/${a}`, { headers })).json;
  same(await tables(), before, 'reading makes no table and no role');
  const nothingFile = path.join(TMP, 'pages-nothing.json');
  fs.writeFileSync(nothingFile, JSON.stringify(nothing));
  await smoke('an app with nothing', nothingFile, 30);
} finally { await s.stop(); }

const casesOf = (...files) => files.flatMap(f => [...fs.readFileSync(path.join(ROOT, 'tests/pages', f), 'utf8').matchAll(/^ {2,4}async (\w+)\(\) \{$/gm)].map(m => m[1])).sort();
async function pages(cases, dom, ...only) {
  const r = await run([path.join(ROOT, 'tests/pages/pages.js'), path.join(ROOT, 'runtime/ui'), file, ...only], { bin: process.execPath, env: { LYN_TEST_DOM: dom }, timeout: 300000 });
  const seen = [];
  for (const line of r.out.split('\n').filter(Boolean)) {
    let c; try { c = JSON.parse(line); } catch { check(false, `${dom}: a case per line`, line.slice(0, 1000)); continue; }
    seen.push(c.name);
    check(c.ok, `${dom}: ${c.name}`, String(c.message).slice(0, 1500));
  }
  same(seen.sort(), cases, `${dom}: every case ran`);
}
const activity = casesOf('activity.js');
check(activity.length > 10, 'the cases are found');
await pages([...casesOf('pages.js', 'access.js'), ...activity].sort(), './dom.js');
if (fs.existsSync(path.join(ROOT, 'tests/pages/node_modules/jsdom'))) await pages(activity, './jsdom.js', 'activity');
else if (process.env.CI) check(false, 'CI has jsdom: npm ci --ignore-scripts in tests/pages');
else console.log('  no jsdom here (npm ci --ignore-scripts in tests/pages): the cases of activity.js ran in dom.js only');

// ---------------------------------------------------------------------------------------------------------------------
// A page of an app, not of Studio: what a <textarea value={...}> has in it when the browser's code has started. Browsers drop
// the first line break of a textarea, and a textarea in a condition or a list is made anew by the browser.
// ---------------------------------------------------------------------------------------------------------------------
if (fs.existsSync(path.join(ROOT, 'tests/pages/node_modules/jsdom'))) {
  const { JSDOM } = createRequire(path.join(ROOT, 'tests/pages/package.json'))('jsdom');
  const texts = { break: 'X"0A" "after a break"', two: 'X"0A" X"0A" "after two"', plain: '"plain </textarea><b>text</b>"' }, want = { break: '\nafter a break', two: '\n\nafter two', plain: 'plain </textarea><b>text</b>' };
  const fields = Object.keys(texts).map(n => `       01 WS-${n.toUpperCase().padEnd(16)} PIC X(60)   VALUE SPACES IS STATE.`).join('\n') + '\n       01 WS-ON              PIC 9       VALUE 1 IS STATE.\n       01 WS-ROWS            PIC X(200)  VALUE \'[{"t":"one"},{"t":"two\\nlines"}]\' IS JSON IS STATE.\n       01 WS-ODD             PIC X(200)  VALUE \'[{"t":true},{"t":false},{"t":null},{"t":7},{"t":"\\nx"},{"t":"\\r\\ny"}]\' IS JSON.';
  const area = n => `<textarea id="${n}" value={WS-${n.toUpperCase()}}></textarea>{WS-ON = 1 ? <textarea id="if-${n}" value={WS-${n.toUpperCase()}}></textarea> : null}`;
  const dir = app('pages-textarea', { 'ui/pages/Index.lyncb': program('Index', fields, `${Object.entries(texts).map(([n, v]) => `           STRING ${v} DELIMITED BY SIZE INTO WS-${n.toUpperCase()}`).join('\n')}
           RETURN ( <main>${Object.keys(texts).map(area).join('')}{WS-ROWS.map((r) => (<textarea class="row" value={r.t}></textarea>))}{WS-ODD.map((o) => (<textarea class="odd" value={o.t}></textarea>))}<button onClick={COMPUTE WS-ON = 1 - WS-ON}>{WS-ON}</button></main> ).`) });
  s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
  try {
    const html = (await ask(s, '/')).text;
    check(html.includes('>\n\nafter a break') && html.includes('>\n\n\nafter two') && html.includes('>plain &lt;/textarea'), 'the server writes one line break more', html.slice(html.indexOf('<main'), html.indexOf('<main') + 900));
    same([...html.matchAll(/<textarea class="odd"[^>]*>([^<]*)</g)].map(m => m[1].replace(/\r/g, '')), ['1', '', '', '7', '\n\nx', '\n\ny'], 'also of a value that is true, a number or begins with either line break');
    const errors = [], dom = await JSDOM.fromURL(`${s.base}/`, { runScripts: 'dangerously', resources: 'usable', beforeParse: w => { w.addEventListener('error', e => errors.push(String(e.message))); w.fetch = () => new Promise(() => {}); w.scrollTo = () => {}; } });
    const d = dom.window.document;
    await new Promise(r => { if (d.readyState === 'complete') r(); else dom.window.addEventListener('load', r); });
    for (let i = 0; i < 50 && !d.querySelector('button').textContent.includes('1'); i++) await new Promise(r => setTimeout(r, 50));
    const values = () => Object.fromEntries([...d.querySelectorAll('textarea[id]')].map(t => [t.id, t.value]));
    const all = Object.fromEntries(Object.entries(want).flatMap(([n, v]) => [[n, v], [`if-${n}`, v]]));
    same([values(), [...d.querySelectorAll('.row')].map(t => t.value)], [all, ['one', 'two\nlines']], 'each has its whole text when the page has started');
    d.querySelector('#if-plain').value = 'typed meanwhile';
    const click = async () => { d.querySelector('button').click(); await new Promise(r => setTimeout(r, 100)); };
    await click();
    same([d.querySelectorAll('textarea[id]').length, values()], [3, want], 'the state works: those in a condition are gone, the others are as they were');
    await click();
    same([values(), errors], [all, []], 'and come back with their text');
    dom.window.close();
  } finally { await s.stop(); }
}
// ---------------------------------------------------------------------------------------------------------------------
// What a visitor typed, ticked or chose before the page's scripts ran stays, where the server wrote the field for the value
// the state has; a select shows the state. In a block that keeps the server's fields (keep-), in one that makes them again
// (copy-), right behind text and values (text-), and in rows. (After lyn-php's tests/js/typed-before.js.)
// ---------------------------------------------------------------------------------------------------------------------
if (fs.existsSync(path.join(ROOT, 'tests/pages/node_modules/jsdom'))) {
  const { JSDOM } = createRequire(path.join(ROOT, 'tests/pages/package.json'))('jsdom');
  const fields = `       01 WS-N               PIC 9(3)    VALUE 0 IS STATE.
       01 WS-TEXT            PIC X(20)   VALUE "saved" IS STATE.
       01 WS-NOTE            PIC X(20)   VALUE "a note" IS STATE.
       01 WS-NUM             PIC 9(3)    VALUE 5 IS STATE.
       01 WS-ZERO            PIC 9(3)    VALUE 0 IS STATE.
       01 WS-NONE            PIC X(20)   VALUE SPACES IS STATE.
       01 WS-YES             PIC 9       VALUE 1 IS STATE.
       01 WS-PICK            PIC X       VALUE "a" IS STATE.
       01 WS-ROWS            PIC X(60)   VALUE '[{"id":1},{"id":2},{"id":3}]' IS JSON IS STATE.`;
  const inputs = b => `<input id="${b}-text" value={WS-TEXT} onInput={MOVE EVENT-VALUE TO WS-TEXT} /><input id="${b}-number" type="number" value={WS-NUM} />
                   <input id="${b}-range" type="range" value={WS-NUM} /><input id="${b}-zero" value={WS-ZERO} /><input id="${b}-none" value={WS-NONE} /><input id="${b}-free" type="range" />
                   <input id="${b}-hidden" type="hidden" value={WS-TEXT} /><textarea id="${b}-note" value={WS-NOTE} onInput={MOVE EVENT-VALUE TO WS-NOTE}></textarea>
                   <input id="${b}-on" type="checkbox" checked={WS-YES = 1} onChange={MOVE EVENT-CHECKED TO WS-YES} /><input id="${b}-off" type="checkbox" checked={WS-YES = 0} />
                   <input id="${b}-a" type="radio" name="${b}" checked={WS-PICK = "a"} /><input id="${b}-b" type="radio" name="${b}" checked={WS-PICK = "b"} /><input id="${b}-c" type="radio" name="${b}" checked={WS-PICK = "c"} />
                   <select id="${b}-select" value={WS-PICK}><option>a</option><option>b</option><option>c</option></select>`;
  const dir = app('pages-typed', { 'ui/pages/Index.lyncb': program('Index', fields, `           RETURN (
               <form>
                   <button type="button" onClick={ADD 1 TO WS-N}>{WS-N}</button><button type="button" id="new" onClick={MOVE "new" TO WS-TEXT; MOVE 6 TO WS-NUM; MOVE "b" TO WS-PICK}>new</button>
                   <div>{WS-N < 99 ? <section>${inputs('keep')}</section> : null}</div>
                   <div>{WS-N < 99 ? <section><i>{WS-N}</i>{WS-N < 98 ? <u>${inputs('copy')}</u> : null}</section> : null}</div>
                   <div>{WS-N < 99 ? <p>{WS-N} of {WS-NUM} and {WS-NONE}${inputs('text')} {WS-N}</p> : null}</div>
                   <ul>{WS-ROWS.map((r) => (<li key={r.id}><b>{WS-N}</b><input class="row" type="radio" name="row" checked={r.id = 1} /></li>))}</ul>
               </form>
           ).`),
    'ui/pages/mixed.lyncb': program('Mixed', `       01 WS-N               PIC 9(3)    VALUE 0 IS STATE.
       01 WS-NAME            PIC X(20)   VALUE "Ana" IS STATE.
       01 WS-NONE            PIC X(20)   VALUE SPACES IS STATE.
       01 WS-ON              PIC 9       VALUE 1 IS STATE.
       01 WS-ROWS            PIC X(99)   VALUE '[{"id":1,"a":7,"b":"x"},{"id":2,"a":5,"b":"y"},{"id":3,"a":2,"b":""}]' IS JSON IS STATE.`, `           RETURN (
               <div>
                   <button type="button" id="add" onClick={ADD 1 TO WS-N}>add</button><button type="button" id="say" onClick={MOVE "e" TO WS-NONE}>say</button>
                   <button type="button" id="turn" onClick={COMPUTE WS-ON = 1 - WS-ON}>turn</button>
                   <div id="both">{WS-ON = 1 ? <b>{WS-NAME} {WS-N}</b> : null}</div>
                   <div id="pair">{WS-ON = 1 ? <b>{WS-N}{WS-N}</b> : null}</div>
                   <div id="gap">{WS-ON = 1 ? <b>{WS-NONE}[{WS-NONE}]{WS-N}</b> : null}</div>
                   <div id="none">{WS-ON = 1 ? <b>{WS-NONE}{WS-NONE}<i>i</i></b> : null}</div>
                   <div id="rows">{WS-ON = 1 ? <ol>{WS-N} rows{WS-ROWS.map((r) => (<li key={r.id}>{r.b}{r.a}{r.b}<input value={r.b} /></li>))}</ol> : null}</div>
               </div>
           ).`) });
  s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
  try {
    /** A page with its scripts in it */
    const whole = async address => {
      let html = (await ask(s, address)).text;
      for (const [tag, src] of [...html.matchAll(/<script\b[^>]*\bsrc="([^"]*)"[^>]*><\/script>/g)]) { const js = await ask(s, src.replace(/&amp;/g, '&')); check(js.status === 200, `${src} is served`); html = html.replace(tag, () => `<script>${js.text.replace(/<\/script/g, '<\\/script')}</script>`); }
      return html;
    };
    const typing = await whole('/'), mixed = await whole('/mixed');
    const BOTH = ['keep', 'copy', 'text'], NAMES = ['text', 'number', 'range', 'zero', 'none', 'free', 'hidden', 'note', 'select'];
    const saved = ['saved', '5', '5', '0', '', '50', 'saved', 'a note', 'a'], typed = ['typed', '7', '7', '12', 'some', '80', 'saved', 'my note', 'a'];
    /** The page after the visitor, who comes before its scripts */
    const visit = async (before, edit = h => h, html = typing) => {
      const code = [], errors = [], page = edit(html).replace(/<script(?![^>]*type="(?!text\/javascript|module))[^>]*>([\s\S]*?)<\/script>/g, (_, js) => { code.push(js); return ''; });
      const { window: w } = new JSDOM(page, { url: `${s.base}/`, runScripts: 'outside-only' }), $ = id => w.document.getElementById(id);
      Object.assign(w, { matchMedia: () => ({ matches: false, addEventListener() {} }), scrollTo() {}, fetch: () => new Promise(() => {}), EventSource: class { addEventListener() {} close() {} } });
      w.addEventListener('error', e => errors.push(String(e.message))); w.addEventListener('lyn:error', e => errors.push(String(e.detail?.error || e.detail)));
      if (w.document.readyState === 'loading') await new Promise(r => w.document.addEventListener('DOMContentLoaded', r));
      before($, w); const first = $('keep-text');
      for (const js of code) w.eval(js);
      await sleep(30);
      const click = async sel => { w.document.querySelector(sel).click(); await sleep(30); };
      return { $, w, errors, click, kept: first === $('keep-text'), values: b => NAMES.map(n => $(`${b}-${n}`).value), checked: b => ['on', 'off', 'a', 'b', 'c'].filter(n => $(`${b}-${n}`).checked).join(), rows: () => [...w.document.querySelectorAll('.row')].map(r => r.checked) };
    };
    const type = $ => BOTH.forEach(b => NAMES.forEach((n, i) => { if (!['hidden', 'select'].includes(n)) $(`${b}-${n}`).value = typed[i]; else if (n === 'select') $(`${b}-${n}`).value = 'c'; }));
    const choose = ($, w) => { BOTH.forEach(b => { $(`${b}-on`).checked = false; $(`${b}-off`).checked = true; $(`${b}-c`).checked = true; }); w.document.querySelectorAll('.row')[1].checked = true; };
    let p = await visit(() => {});
    for (const b of BOTH) same([p.values(b), p.checked(b)], [saved, 'on,a'], `nobody typed: ${b} shows the state`);
    same([p.kept, p.rows(), p.errors], [true, [true, false, false], []], 'and one block keeps the server\'s fields');
    await p.click('#new');
    for (const b of BOTH) same([p.values(b), p.checked(b)], [['new', '6', '6', '0', '', '50', 'new', 'a note', 'b'], 'on,b'], `a new state is shown in ${b}`);
    p = await visit(type);
    for (const b of BOTH) same(p.values(b), typed, `typed before the scripts ran: it stays in ${b}, and the select shows the state`);
    await p.click('button');
    for (const b of BOTH) same(p.values(b).filter((_, i) => NAMES[i] !== 'free'), saved.filter((_, i) => NAMES[i] !== 'free'), `nothing told the state: the next rendering of ${b} shows it`);
    for (const [event, n, want] of [['copy-text', 'text', 'typed'], ['keep-note', 'note', 'my note']]) {
      p = await visit(type);
      p.$(event).dispatchEvent(new p.w.Event('input', { bubbles: true }));
      await sleep(30);
      same(BOTH.map(b => p.$(`${b}-${n}`).value), BOTH.map(() => want), `the first event of ${event} tells the state what was typed`);
    }
    p = await visit(choose);
    for (const b of BOTH) same(p.checked(b), 'off,c', `ticked and chosen before the scripts ran: ${b} keeps it`);
    same([p.rows(), p.errors], [[false, true, false], []], 'also over the rows of a list');
    /* A page that was kept somewhere while the state changed: what the state says counts */
    p = await visit(($, w) => { type($); choose($, w); }, h => { const all = [...h.matchAll(/"WS_TEXT":"saved"/g)]; check(all.length === 1, 'the page carries its state', h.slice(h.indexOf('data-pe-state'), h.indexOf('data-pe-state') + 500)); return h.replace('"WS_TEXT":"saved"', '"WS_TEXT":"newer"').replace('"WS_PICK":"a"', '"WS_PICK":"b"'); });
    for (const b of BOTH) same([p.$(`${b}-text`).value, p.$(`${b}-number`).value, p.checked(b).split(',').pop()], ['newer', '7', 'b'], `markup of another state: ${b} shows the state, and keeps what was typed where the value is the same`);
    /* Text of several values is one node in the server's page: each value gets its own when the page starts, and what stands behind
       them stays the server's. (After BlocksMixedText in lyn-php's tests/BlocksTest.php.) */
    const texts = el => [...el.childNodes].filter(n => n.nodeType === 3).map(n => n.nodeValue), of = (p, ...ids) => ids.map(id => texts(p.$(id).querySelector('b')));
    const behind = $ => [...$('none').querySelectorAll('i'), ...$('rows').querySelectorAll('li, input')], shown = p => [...p.$('rows').querySelectorAll('ol, li')].map(texts);
    let served;
    p = await visit($ => { served = behind($); served.at(-1).value = 'typed'; }, h => h, mixed);
    same(of(p, 'both', 'pair', 'gap', 'none'), [['Ana', ' ', '0'], ['0', '0'], ['', '[', '', ']', '0'], ['', '']], 'a node for each value and each text between them, also for an empty one');
    same(shown(p), [['0', ' rows'], ['x', '7', 'x'], ['y', '5', 'y'], ['', '2', '']], 'so in rows');
    const stay = () => { const now = behind(p.$); return now.length === served.length && now.every((el, i) => el === served[i]); };
    same([served.length, stay(), served.at(-1).value], [7, true, 'typed'], 'what stands behind them is the server\'s, with what was typed');
    await p.click('#add'); await p.click('#say');
    same(of(p, 'both', 'pair', 'gap', 'none'), [['Ana', ' ', '1'], ['1', '1'], ['e', '[', 'e', ']', '1'], ['e', 'e']], 'a change writes the pieces of its value');
    same([shown(p)[0], stay()], [['1', ' rows'], true], 'and touches nothing else');
    await p.click('#turn'); same(p.$('both').textContent + p.$('rows').textContent, '', 'they go');
    await p.click('#turn'); same([of(p, 'both', 'pair'), shown(p).length, p.errors], [[['Ana', ' ', '1'], ['1', '1']], 4, []], 'and come again');
    /* A page that is out of date: other text, no text where there is some now, an element in the text's place, text where there is none now */
    const old = (h, from, to) => { check(h.split(from).length === 2, `the page has ${from}`, h); return h.replace(from, () => to); };
    p = await visit($ => { served = behind($); }, h => [['<b>Ana 0</b>', '<b>Bo 12</b>'], ['<b>00</b>', '<b></b>'], ['<b>[]0</b>', '<b><u>old</u></b>'], ['<b><i>i</i></b>', '<b>old<i>i</i></b>'],
      ['<ol>0 rows', '<ol><u>old</u>']].reduce((page, [from, to]) => old(page, from, to), h), mixed);
    same([...of(p, 'both', 'pair', 'gap', 'none'), shown(p)[0]], [['Ana', ' ', '0'], ['0', '0'], ['', '[', '', ']', '0'], ['', ''], ['0', ' rows']], 'a page that is out of date is brought up to date');
    same([['both', 'pair', 'gap', 'none'].map(id => p.$(id).innerHTML.replace(/<!--.*?-->/g, '')), p.$('rows').querySelectorAll('u').length, stay(), p.errors], [['<b>Ana 0</b>', '<b>00</b>', '<b>[]0</b>', '<b><i>i</i></b>'], 0, true, []],
      'with nothing left of the old one, and the rest of it stays');
  } finally { await s.stop(); }
}
// ---------------------------------------------------------------------------------------------------------------------
// The server starts again while a page is open (a new version, or an error ended its process): the page goes on asking for what
// came after the last number it saw, so the events after the start have higher ones.
// ---------------------------------------------------------------------------------------------------------------------
{
  const dir = app('pages-live', {
    'ui/pages/Index.lyncb': program('Index', '       01 WS-SCORE           PIC 9(6)    VALUE 0 IS LIVE "score".', '           RETURN ( <main><p>{WS-SCORE}</p></main> ).'),
    // The program has read its value, and then something changes it
    'ui/pages/late.lyncb': program('Late', '       01 WS-SCORE           PIC 9(6)    VALUE 0 IS LIVE "late".', `           MOVE 5 TO WS-SCORE
           CALL "LYN-LIVE-EMIT" USING "late" "6"
           RETURN ( <main><p>{WS-SCORE}</p></main> ).`),
    'ui/Api.lyncb': [
      program('RULES', none, `           CALL "LYN-LIVE-ALLOW" USING "score" "public"
           CALL "LYN-LIVE-ALLOW" USING "late" "public"
           CALL "LYN-LIVE-ALLOW" USING "table:paid" "public"
           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE paid (n INTEGER)"${back}`, '*> @Init\n'),
      program('API-PAY', '       01 WS-HOW             PIC X(8)    VALUE SPACES.', `           CALL "LYN-BODY-GET" USING "how" WS-HOW
           CALL "LYN-DB-EXEC" USING "BEGIN" "[]"
           CALL "LYN-DB-EXEC" USING "INSERT INTO paid VALUES (1)" "[]"
           CALL "LYN-DB-EXEC" USING "INSERT INTO paid VALUES (2)" "[]"
           CALL "LYN-DB-EXEC" USING WS-HOW "[]"
           CALL "LYN-RES-JSON" USING "{}"${back}`, '*> @Endpoint(POST, "/api/pay")\n'),
      program('API-SCORE', '       01 WS-POINTS          PIC X(6)    VALUE SPACES.', `           CALL "LYN-BODY-GET" USING "points" WS-POINTS\n           CALL "LYN-LIVE-EMIT" USING "score" WS-POINTS\n           CALL "LYN-RES-JSON" USING "{}"${back}`, '*> @Endpoint(POST, "/api/score")\n'),
    ].join('\n') });
  const env = { env: { LYN_JOBS: 'off' } }, url = '/_lyn/live?channels=score';
  const say = points => ask(s, '/api/score', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ points }) });
  const since = async n => JSON.parse((await ask(s, `${url}&since=${n}`)).text);
  /** What the first event of a stream says */
  const next = (more, headers = {}) => new Promise(r => {
    let text = '';
    const q = http.get(`${s.base}${url}&stream=1${more}`, { agent: false, headers }, res => res.setEncoding('utf8').on('data', d => { text += d; const event = /"payload":"([^"]*)"/.exec(text); if (event) { r(event[1]); q.destroy(); } }).on('error', () => {}));
    q.on('error', () => r(null));
    q.setTimeout(8000, () => q.destroy(new Error('nothing came')));
  });
  let dom;
  s = await serve(dir, PORT, env);
  try {
    if (fs.existsSync(path.join(ROOT, 'tests/pages/node_modules/jsdom'))) {
      const { JSDOM } = createRequire(path.join(ROOT, 'tests/pages/package.json'))('jsdom');
      dom = await JSDOM.fromURL(`${s.base}/`, { runScripts: 'dangerously', resources: 'usable', pretendToBeVisual: true /* a hidden page doesn't ask */, beforeParse: w => { w.fetch = (to, o) => fetch(new URL(to, s.base), o); w.scrollTo = () => {}; } });
    }
    /** What the open page shows, when that is wanted or after eight seconds: it asks by itself, and more often here */
    const shown = async want => {
      const text = () => dom.window.document.querySelector('p').textContent;
      dom.window.lyn?.live?.setIntervalMs(200);
      for (let i = 0; i < 80 && text() !== want; i++) await sleep(100);
      return text();
    };
    for (const n of ['1', '2', '3', '4', '5']) await say(n);
    if (dom) same(await shown('5'), '5', 'an open page shows what was sent');
    const seen = await since(0);
    same([seen.events.map(e => e.payload), seen.events.at(-1).cursor], [['1', '2', '3', '4', '5'], seen.cursor], 'five events, and the number of the last one');
    await s.stop();
    s = await serve(dir, PORT, env);
    const anew = await since(seen.cursor);
    same([anew.events.map(e => [e.channel, e.payload]), (await since(anew.cursor)).events], [[['score', null]], []], 'after the start a page is told once to read again, then there is nothing yet');
    const id = n => ({ 'Last-Event-ID': String(n) }), streams = [next(`&since=${seen.cursor}`), next('', id(seen.cursor))];
    await say('6');
    const now = await since(seen.cursor);
    same([now.events.map(e => e.payload), now.cursor > seen.cursor], [[null, '6'], true], 'the first event after it is newer than those before');
    same(await Promise.all(streams), ['6', '6'], 'also in a stream that goes on where it was');
    if (dom) same(await shown('6'), '6', 'and the page that is still open shows it');
    // What changes a value while the page is being made comes after the page's number: the old value doesn't stay on it
    const html = (await ask(s, '/late')).text, live = JSON.parse(/data-pe-state="c1">(.*?)<\/script>/s.exec(html)?.[1] || '{}').live || {}, [first] = Object.values(live);
    same([/<p>.*5.*<\/p>/.test(html), first?.channel], [true, 'late'], 'the page has the value that its program read');
    same(JSON.parse((await ask(s, `/_lyn/live?channels=late&since=${first?.cursor}`)).text).events.map(e => e.payload), ['6'], 'and hears of the change that came right after it');
    // A table tells when it was written: after the COMMIT, and not when nothing came of it
    const paid = async how => { const from = (await since(0)).cursor, r = await ask(s, '/api/pay', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ how }) }); return [r.status, JSON.parse((await ask(s, `/_lyn/live?channels=table:paid&since=${from}`)).text).events.map(e => e.payload)]; };
    same([await paid('ROLLBACK'), await paid('COMMIT')], [[200, []], [200, [{ table: 'paid' }]]], 'what a transaction wrote is told once it is committed');
    await say('7');
    same(await Promise.all([next(`&since=${now.cursor}`), next('', id(now.cursor)), next('&since=0', id(now.cursor))]), ['7', '7', '7'], 'a stream begins behind the event it names, and one that connects again behind the last it got');
  } finally { dom?.window.close(); await s.stop(); }
}
// ---------------------------------------------------------------------------------------------------------------------
// A file is saved while its page is open: the page becomes the new one where it is and keeps its state, also when it needs more
// of the browser runtime now. And what the runtime does with a component that fails, with other people's HTML, and in lists.
// ---------------------------------------------------------------------------------------------------------------------
if (fs.existsSync(path.join(ROOT, 'tests/pages/node_modules/jsdom'))) {
  const { JSDOM, VirtualConsole } = createRequire(path.join(ROOT, 'tests/pages/package.json'))('jsdom');
  const N = '       01 WS-N               PIC 9(3)    VALUE 0 IS STATE.', markup = (name, text, fields = N) => program(name, fields, `           RETURN ( <main>${text}</main> ).`);
  const part = name => program(name, N, `           RETURN ( <div><button id="${name}" onClick={ADD 1 TO WS-N}>{WS-N}</button></div> ).`);
  const dir = app('pages-hot', {
    'ui/pages/Index.lyncb': markup('Index', '<h1>one</h1>', none),
    'ui/pages/made.lyncb': markup('Made', `<button onClick={ADD 1 TO WS-N}>{WS-N}</button>{WS-N > 0 ? <section><script>window.ran = 1</script><base href="https://other.example/" /><b>rest</b></section> : null}
               <article html={WS-HTML} />`, `${N}\n       01 WS-HTML            PIC X(120)  VALUE '<form><!--theirs--><input name="closest"></form>'.`),
    'ui/pages/pair.lyncb': markup('Pair', '<First /><Second />', none), 'ui/components/First.lyncb': part('First'), 'ui/components/Second.lyncb': part('Second'),
    'ui/pages/rows.lyncb': markup('Rows', '<button onClick={MOVE WS-TURNED TO WS-ROWS}>turn</button>{WS-ROWS.map((r) => (<p key={r.id}><input value={r.id} /></p>))}', ['ROWS', 'TURNED'].map((f, i) =>
      `       01 WS-${f.padEnd(15)} PIC X(60)   VALUE '${JSON.stringify(i ? [{ id: 30 }, { id: 20 }, { id: 10 }] : [{ id: 10 }, { id: 20 }, { id: 30 }])}' IS JSON IS STATE.`).join('\n')) }, { name: 'Hot', database: null });
  const streams = new Set(), file = path.join(dir, 'ui/pages/Index.lyncb'), save = text => fs.writeFileSync(file, text);
  /** EventSource, which jsdom has not */
  class Stream {
    constructor(url) { streams.add(this); this.url = new URL(url, s.base); this.readyState = 0; this.connect(); }
    connect() {
      let text = '';
      const again = () => { if (this.readyState !== 2) { this.readyState = 0; clearTimeout(this.late); this.late = setTimeout(() => this.connect(), 100); } };
      this.request = http.get(this.url, { agent: false }, res => {
        this.readyState = 1;
        res.setEncoding('utf8').on('close', again).on('data', d => {
          text += d;
          for (let i; (i = text.indexOf('\n\n')) >= 0; text = text.slice(i + 2)) { const data = /^data: (.*)$/m.exec(text.slice(0, i)); if (data && this.readyState !== 2) { this.said = true; this.onmessage({ data: data[1] }); } }
        });
      }).on('error', again);
    }
    addEventListener() {}
    close() { this.readyState = 2; clearTimeout(this.late); this.request.destroy(); }
  }
  /** A page with its scripts, once it listens for changes */
  const open = async (address, edit = h => h) => {
    const r = await ask(s, address), errors = [];
    const { window: w } = new JSDOM(edit(r.text), { url: s.base + address, runScripts: 'dangerously', resources: 'usable', pretendToBeVisual: true, virtualConsole: new VirtualConsole(), beforeParse: w => {
      Object.assign(w, { fetch: (to, o) => fetch(new URL(to, s.base), o), scrollTo() {}, EventSource: Stream });
      w.addEventListener('error', e => errors.push(String(e.message)));
      w.addEventListener('lyn:error', e => errors.push(`${e.detail.component}: ${e.detail.error.message}`));
    } });
    await new Promise(r => w.addEventListener('load', r));
    for (let i = 0; i < 100 && ![...streams].at(-1)?.said; i++) await sleep(20);
    const d = w.document, text = sel => d.querySelector(sel)?.textContent ?? null;
    return { w, d, errors, status: r.status, text, click: async sel => { d.querySelector(sel).click(); await sleep(40); } };
  };
  const pages = [], opened = async (...a) => { pages.push(await open(...a)); return pages.at(-1); };
  const until = async (what, test, p) => { for (let i = 0; i < 400 && !test(); i++) await sleep(100); check(test(), what, p.d.body.innerHTML.slice(0, 900)); };
  s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
  try {
    const COUNTER = '<h1>two</h1><button onClick={ADD 1 TO WS-N}>{WS-N}</button>{WS-N > 0 ? <b>more {WS-N}</b> : null}', count = p => [p.text('button'), p.text('b')];
    const wrong = p => p.text('[data-lyn-hmr-overlay]'), p = await opened('/');
    save(markup('Index', COUNTER));
    await until('a page without JavaScript is open, and a counter is put in it', () => p.text('h1') === 'two', p);
    await p.click('button');
    same(count(p), ['1', 'more 1'], 'it counts: what it needs of the browser runtime is there');
    save(markup('Index', COUNTER.replace('two', 'three').replace('more', 'now')));
    await until('a change in markup alone comes on the page', () => p.text('h1') === 'three', p);
    same(count(p), ['1', 'now 1'], 'which keeps its state');
    save(markup('Index', COUNTER.replace('</h1>', '</h2>')));
    await until('a mistake is shown on it', () => /<\/h2> closes <h1>/.test(wrong(p)), p);
    const q = await opened('/');
    same([q.status, /<\/h2> closes <h1>/.test(q.text('pre'))], [500, true], 'and to who opens the page now');
    save(markup('Index', COUNTER.replace('two', 'four')));
    for (const [who, page] of [['the page that was open', p], ['the one with the mistake', q]]) await until(`when it is right again ${who} shows it`, () => page.text('h1') === 'four' && wrong(page) === null, page);
    await p.click('button'); await q.click('button');
    same([count(p), count(q)], [['2', 'more 2'], ['1', 'more 1']], 'and both of them count');
    fs.writeFileSync(path.join(dir, 'lyn.json'), JSON.stringify({ name: 'Another name', database: null }));
    await until('lyn.json has another name for the app: so has the page', () => p.d.title === 'Another name', p);
    fs.writeFileSync(path.join(dir, '.env'), 'LYN_ADMIN_USER=ann\n');
    const loads = []; p.d.addEventListener('lyn:hot', () => loads.push(1));
    await until('a change in .env loads it again too', () => loads.length === 1, p);
    same([count(p), p.errors, q.errors], [['2', 'more 2'], [], []], 'with its state, and without an error');

    /* HTML that others wrote: a form has its fields under their names, also under the name of what every element can do (browsers do that by themselves; test_browser_pages has the same in Chrome) */
    const made = await opened('/made', h => h.replace('</article>', '</article><script>{ const form = document.querySelector("form"); form.closest = form.querySelector("input"); }</script>'));
    same(typeof made.d.querySelector('form').closest, 'object', 'the form has a field instead of closest()');
    await made.click('button');
    same([made.text('button'), made.text('section'), made.d.querySelectorAll('section *').length, made.w.ran, made.d.baseURI], ['1', 'rest', 1, undefined, `${s.base}/made`], 'the page works beside it. And the browser makes no <script> and no <base>');
    same(made.errors.map(e => e.replace(/ element .*/, '')), ['Made: a <script>', 'Made: a <base>'], 'which is said once');
    /* One component fails */
    const pair = await opened('/pair', h => { check(h.split('var c=__cob;').length === 3, 'two components, each with its code', h.slice(-1500)); return h.replace('var c=__cob;', 'throw new Error("no luck");'); });
    await pair.click('#First'); await pair.click('#Second');
    same([pair.text('#First'), pair.text('#Second'), pair.errors], ['0', '1', ['First: no luck']], 'a component whose code fails doesn\'t stop the other one, and its name is said');
    /* Rows with a key move with their fields, and the visitor stays in the one where they are */
    const rows = await opened('/rows'), field = rows.d.querySelectorAll('input')[2];
    field.focus(); field.setSelectionRange(1, 1);
    await rows.click('button');
    same([[...rows.d.querySelectorAll('input')].map(i => i.value), rows.d.querySelector('input') === field, rows.d.activeElement === field, field.selectionStart, rows.errors], [['30', '20', '10'], true, true, 1, []], 'rows in another order: the field is the same one, with the focus');
  } finally { streams.forEach(x => x.close()); pages.forEach(p => p.w.close()); await s.stop(); }
}
done('The shared pages in use');
