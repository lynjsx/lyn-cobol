// A new app works from the first command: what `lyncb new` and `make:crud` print is done here, word by word, and then a
// visitor signs up. Also the names of new files, unknown options, and folders without an app.
// node tests/test_new_app.mjs
import fs from 'node:fs';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { ask, check, chrome, done, LYNCB as LYNC, ports, program, ROOT, rpc, run, same, serve } from './lib.mjs';

const PORT = await ports(), TMP = path.join(ROOT, 'build/tmp');

const EXT = '.lyncb', at = path.join(TMP, 'new app'); // (a blank in it, so that every printed path needs its quotes)
fs.rmSync(at, { recursive: true, force: true });
fs.mkdirSync(at, { recursive: true });
const sh = (command, cwd = at, env = {}) => { const r = spawnSync('sh', ['-c', command], { cwd, env: { ...process.env, ...env }, encoding: 'utf8', timeout: 60000 }); return { code: r.status, out: r.stdout + r.stderr }; };
/** The lines that a command says to type */
const steps = out => out.split('\n').filter(l => l.startsWith('  ') && !l.includes('UPDATE ')).map(l => l.trim());
const files = dir => fs.readdirSync(dir, { recursive: true }).filter(f => !f.startsWith('.lyn-cache') && fs.statSync(path.join(dir, f)).isFile()).sort();
const json = r => r.json ?? r.text;
const API = '';

// ---------------------------------------------------------------------------------------------------------------------
// The four presets: every printed step works
// ---------------------------------------------------------------------------------------------------------------------
const COMMON = ['.env', '.gitignore', 'database/migrations/.gitkeep', 'lyn.json'];
const PAGES = ['public/style.css', 'ui/pages/Index', 'ui/pages/Layout', 'ui/pages/NotFound'];
const SIGN_IN = ['database/migrations/2026_01_01_000001_create_users.sql', 'ui/Account', 'ui/pages/Dashboard', 'ui/pages/Login', 'ui/pages/Register'];
const HAS = {
  default: [...COMMON, ...PAGES, ...SIGN_IN, 'ui/components/Tickets'], minimal: [...COMMON, ...PAGES], api: [...COMMON, 'ui/api/Ping'],
  saas: [...COMMON, ...PAGES, ...SIGN_IN, 'database/migrations/2026_01_01_000002_create_projects.sql', 'ui/pages/Projects', 'ui/pages/Settings'],
};
for (const [preset, args] of Object.entries({ default: '', minimal: ' --minimal', api: ' --preset=api', saas: ' --saas' })) {
  const name = `it's ${preset}`, dir = path.join(at, name), made = await run(['new', name, ...args.split(' ').filter(Boolean)], { cwd: at });
  check(made.code === 0, `new${args}`, made.out);
  same(files(dir), HAS[preset].map(f => f.startsWith('ui/') ? f + EXT : f).sort(), `new${args}: its files`);
  same(fs.statSync(path.join(dir, '.env')).mode & 0o777, 0o600, `new${args}: only you read .env`);
  const todo = steps(made.out), sign = ['default', 'saas'].includes(preset);
  same([todo.length, todo[0], todo.at(-1).endsWith(' serve'), todo.some(s => s.endsWith(' migrate'))], [sign ? 3 : 2, `cd 'it'\\''s ${preset}'`, true, sign], `new${args}: the steps`);
  const before = sh(todo.slice(0, -1).join(' && '));
  check(before.code === 0, `new${args}: the steps before the last one work as printed`, before.out);
  const checked = sh(`${todo[0]} && ${todo.at(-1).replace(/ serve$/, ' check')}`);
  check(checked.code === 0, `new${args}: no mistakes`, checked.out);
  const s = await serve(dir, PORT);
  const first = await ask(s, preset === 'api' ? '/api/ping' : '/');
  same(first.status, 200, `new${args}: the address that it names answers`);
  if (preset !== 'api') check(/<title>It(&#39;|&#x27;|')s [A-Z]/.test(first.text), `new${args}: the page has the app's name`, first.text.slice(0, 300));
  else {
    same(json(await ask(s, '/api/greet', { method: 'POST', body: '{"name":"Ann"}', headers: { 'Content-Type': 'application/json' } })), { message: 'Hello, Ann' }, 'api: a POST');
    same((await ask(s, '/api/greet', { method: 'POST', body: '{}', headers: { 'Content-Type': 'application/json' } })).status, 422, 'api: a POST without a name');
  }
  check(!/hasn't run|haven't run/.test(s.log), `new${args}: nothing waits`, s.log);
  same((await ask(s, '/nowhere')).status, 404, `new${args}: a wrong address`);
  if (sign) await signing(s, preset);
  await s.stop();
  const git = sh('git init -q && git add -A && git status --porcelain', dir);
  check(!/\.env|cache|sqlite|storage/.test(git.out), `new${args}: git takes only the app`, git.out);
}

/** Signing up, in and out, and who sees what */
async function signing(s, preset) {
  for (const p of ['/dashboard', ...(preset === 'saas' ? ['/projects', '/settings'] : [])]) {
    const r = await ask(s, p);
    same([r.status, r.headers.location], [302, '/login'], `${preset}: ${p} needs a sign-in`);
  }
  for (const [why, given] of Object.entries({ 'a short password': ['Ann', 'ann@example.com', 'short12'], 'no address': ['Ann', 'ann', 'long enough'], 'no name': ['', 'ann@example.com', 'long enough'] }))
    same((await rpc(s, `${API}registerUser`, given)).status, 400, `${preset}: signing up with ${why}`);
  const ann = await rpc(s, `${API}registerUser`, ['Ann', 'Ann@example.com', 'long enough']);
  check(ann.status === 200 && ann.cookie, `${preset}: signing up`, ann.text);
  const twice = await rpc(s, `${API}registerUser`, ['Eve', 'ann@example.com', 'another one']);
  check(twice.status === 400 && !twice.cookie.includes('='), `${preset}: an address has one account, whatever its capitals`, twice.text);
  const board = await ask(s, '/dashboard', { headers: { Cookie: ann.cookie } });
  check(board.status === 200 && board.text.includes('Hello, Ann'), `${preset}: the dashboard`, board.text.slice(0, 300));
  same([(await ask(s, '/login', { headers: { Cookie: ann.cookie } })).headers.location, (await ask(s, '/register', { headers: { Cookie: ann.cookie } })).headers.location], ['/dashboard', '/dashboard'], `${preset}: who is signed in needs no form`);
  const wrong = await rpc(s, `${API}signIn`, ['ann@example.com', 'long enoughx']), nobody = await rpc(s, `${API}signIn`, ['bob@example.com', 'long enoughx']);
  same([wrong.status, json(wrong)], [nobody.status, json(nobody)], `${preset}: a wrong password and no account are told the same`);
  if (preset === 'saas') await projects(s, ann.cookie);
  await rpc(s, `${API}signOut`, [], ann.cookie);
  same((await ask(s, '/dashboard', { headers: { Cookie: ann.cookie } })).status, 302, `${preset}: signed out`);
  const again = await rpc(s, `${API}signIn`, ['ann@example.com', preset === 'saas' ? 'quite another' : 'long enough']);
  check(again.status === 200 && again.cookie, `${preset}: signed in again`, again.text);
  let limited = 0;
  for (let i = 0; i < 12; i++) limited += (await rpc(s, `${API}signIn`, ['ann@example.com', `guess ${i}`])).status === 429;
  check(limited > 0, `${preset}: the tries are counted`);
}

async function projects(s, ann) {
  const P = '';
  for (const [fn, args] of [['addProject', ['x']], ['deleteProject', [1]], ['renameMe', ['x']], ['changePassword', ['long enough', 'quite another']]])
    same((await rpc(s, P + fn, args)).status, 401, `saas: ${fn} needs a sign-in`);
  const bob = (await rpc(s, `${API}registerUser`, ['Bob', 'bob@example.com', 'long enough'])).cookie;
  const mine = json(await rpc(s, `${P}addProject`, ['Secret plan'], ann)).result;
  same(mine.map(p => p.name), ['Secret plan'], 'saas: a project');
  same((await rpc(s, `${P}addProject`, [''], ann)).status, 400, 'saas: a project without a name');
  check(!(await ask(s, '/projects', { headers: { Cookie: bob } })).text.includes('Secret plan'), "saas: nobody sees another's projects");
  same((await rpc(s, `${P}deleteProject`, [mine[0].id], bob)).status, 400, "saas: nobody deletes another's project");
  check((await ask(s, '/projects', { headers: { Cookie: ann } })).text.includes('Secret plan'), 'saas: it is still there');
  same(json(await rpc(s, `${P}deleteProject`, [mine[0].id], ann)).result, [], 'saas: deleted');
  same(json(await rpc(s, `${P}renameMe`, ['Anna'], ann)).result, 'Saved.', 'saas: another name');
  check((await ask(s, '/settings', { headers: { Cookie: ann } })).text.includes('Anna'), 'saas: the settings show it');
  same((await rpc(s, `${P}renameMe`, [''], ann)).status, 400, 'saas: no name');
  same([(await rpc(s, `${P}changePassword`, ['wrong', 'quite another'], ann)).status, (await rpc(s, `${P}changePassword`, ['long enough', 'short'], ann)).status], [400, 400], 'saas: a new password needs the old one, and 8 characters');
  same((await rpc(s, `${P}changePassword`, ['long enough', 'quite another'], ann)).status, 200, 'saas: a new password');
  same((await ask(s, '/dashboard', { headers: { Cookie: ann } })).status, 302, 'saas: it signs out everywhere');
}

// The form in a browser says what is wrong
const shop = path.join(at, "it's default");
{
  const s = await serve(shop, PORT), browser = await chrome(PORT + 1, 'jsdom');
  if (browser) {
    const p = await browser.page();
    await p.go(`${s.base}/login`);
    await p.js(`(() => { for (const [n, v] of [['email', 'ann@example.com'], ['password', 'not this one']]) { const i = document.querySelector('input[name=' + n + ']'); i.value = v; i.dispatchEvent(new Event('input', { bubbles: true })); } document.querySelector('form').dispatchEvent(new Event('submit', { bubbles: true, cancelable: true })); })()`);
    await p.until(`document.querySelector('[role=alert]')?.textContent === 'Wrong email or password'`, 'the form says that the password is wrong');
    check(true, 'the form says that the password is wrong');
    await browser.close();
  }
  await s.stop();
}

// ---------------------------------------------------------------------------------------------------------------------
// make:crud ends in a page that works
// ---------------------------------------------------------------------------------------------------------------------
const crud = await run(['make:crud', 'Product', '--fields=name:string,price:float'], { cwd: shop });
check(crud.code === 0 && crud.out.includes('/products'), 'make:crud', crud.out);
const todo = steps(crud.out);
same([todo.length, todo[0].endsWith(' migrate'), todo[1].endsWith(' serve')], [2, true, true], 'make:crud: the steps');
check(sh(todo[0], shop).code === 0, 'make:crud: its migration runs as printed');
const sql = fs.readdirSync(path.join(shop, 'database/migrations')).find(f => f.endsWith('_create_products.sql'));
check(/name TEXT[^]*price REAL/.test(fs.readFileSync(path.join(shop, 'database/migrations', sql), 'utf8')), 'make:crud: the table has the fields');
const users = await run(['make:crud', 'User'], { cwd: shop }), open = await run(['make:crud', 'Tea', 'name:string', 'grams:int', '--public'], { cwd: path.join(shop, 'ui/pages') });
check(users.code === 0 && users.out.includes('role admin') && open.code === 0 && open.out.includes('Everybody may open it'), 'make:crud says who may open the page; from a folder in the app, too', users.out + open.out);
check((await run(['migrate'], { cwd: shop })).code === 0, 'the migration of teas');
{
  const s = await serve(shop, PORT), cookie = (await rpc(s, `${API}registerUser`, ['Cy', 'cy@example.com', 'long enough'])).cookie;
  const get = async (p, who = '') => { const r = await ask(s, p, { headers: who ? { Cookie: who } : {} }); return [r.status, r.headers.location ?? '']; };
  same([await get('/products'), await get('/users'), await get('/teas')], [[302, '/login'], [302, '/login'], [200, '']], 'signed out: only the public page');
  same([await get('/products', cookie), await get('/users', cookie)], [[200, ''], [403, '']], 'signed in: the accounts are for administrators');
  same((await rpc(s, 'PRODUCTS-CREATE', ['Mug', 12])).status, 401, 'signed out: no row is added');
  same(json(await rpc(s, 'PRODUCTS-CREATE', ['Mug', '12.5'], cookie)).result, 'Added', 'signed in: a row is added');
  same((await rpc(s, 'USERS-DELETE', ['1'], cookie)).status, 403, 'nobody but an administrator deletes an account');
  const role = users.out.match(/UPDATE .*/)[0].replace('you@example.com', 'cy@example.com');
  const studio = { 'X-Lyn-Studio': '1', 'Content-Type': 'application/json' };
  const ran = await ask(s, '/_lyn/studio/api/db/query', { method: 'POST', headers: studio, body: JSON.stringify({ sql: role, allowWrite: true }) });
  check(ran.status === 200, 'the printed statement runs in Studio', ran.text);
  same(await get('/users', cookie), [200, ''], 'and then the page of the accounts opens');
  await s.stop();
}
const refused = {
  'an unknown type': [['Cup', 'name:strin'], 'strin'], 'a page that is there': [['Product'], '--force'], 'an unknown option': [['Cup', 'name', '--foo'], '--foo'],
  'both': [['Cup', 'name:string', '--auth', '--public'], 'Usage'], 'no name': [[], 'Usage'], 'no fields': [['Cup'], 'fields'], 'too many words': [['Cup', '.', 'x', 'y'], 'Usage'],
};
const was = files(shop);
for (const [why, [args, says]] of Object.entries(refused)) { const r = await run(['make:crud', ...args], { cwd: shop }); check(r.code === 1 && r.out.includes(says), `make:crud refuses ${why}`, r.out); }
same(files(shop), was, 'and writes nothing');
await run(['make:crud', 'Cup', '--fields=name:string', '--auth'], { cwd: shop });
const waits = await run(['make:crud', 'Cup', '--fields=name:string', '--force'], { cwd: shop });
check(waits.code === 1 && waits.out.includes('lyncb migrate'), 'make:crud: its migration has to run first', waits.out);
check(fs.readFileSync(path.join(shop, `ui/pages/Cups${EXT}`), 'utf8').includes('@Auth\n'), 'make:crud --auth');
const bare = path.join(at, "it's minimal"), alone = await run(['make:crud', 'Cup', 'name:string'], { cwd: bare });
check(alone.code === 0 && alone.out.includes('no page /login'), 'make:crud in an app without a sign-in says so', alone.out);

// ---------------------------------------------------------------------------------------------------------------------
// Other new files, and the order of migrations
// ---------------------------------------------------------------------------------------------------------------------
const make = async (...args) => (await run(args, { cwd: bare }));
for (const a of ['zebra', 'create_notes', 'add_color', 'create_kites_table']) check((await make('make:migration', a)).code === 0, `make:migration ${a}`);
const order = fs.readdirSync(path.join(bare, 'database/migrations')).filter(f => f.endsWith('.sql')).sort();
same(order.map(f => f.slice(18, -4)), ['create_cups', 'zebra', 'create_notes', 'add_color', 'create_kites_table'], 'migrations of one second run in the order in which they were made');
check(order.every(f => /^\d{4}_\d\d_\d\d_\d{6}_/.test(f)) && Math.abs(Date.UTC(...order[0].slice(0, 10).split('_').map((n, i) => n - (i === 1)), order[0].slice(11, 13), order[0].slice(13, 15)) - Date.now()) < 180000, 'their names are in UTC', order);
fs.writeFileSync(path.join(bare, 'database/migrations/2099_12_31_235959_far.sql'), '-- nothing\n-- down\n-- nothing\n');
await make('make:migration', 'after_it');
check(fs.existsSync(path.join(bare, 'database/migrations/2100_01_01_000000_after_it.sql')), 'a new one is later than the newest');
same([(await make('migrate:status')).out.split('\n').filter(l => l.includes('pending')).length, (await make('migrate')).code, (await make('migrate:status')).out.includes('pending')], [7, 0, false], 'migrate:status and migrate');
const back = await make('migrate:rollback');
check(back.code === 0 && back.out.split('\n').filter(l => l.startsWith('Rolled back')).length === 7 && (await make('migrate:status')).out.includes('pending'), 'migrate:rollback', back.out);
same([(await make('migrate:rollback')).out.trim(), (await make('migrate')).code], ['Nothing to roll back', 0], 'nothing more to undo');
for (const a of [['make:page', 'about'], ['make:page', 'shop/price-list'], ['make:page', 'teas/[id]'], ['make:component', 'PriceTag']]) { const r = await make(...a); check(r.code === 0 && r.out.startsWith('Made ui/'), a.join(' '), r.out); }
for (const a of [['make:page', 'about'], ['make:page', '../x'], ['make:page', 'a//b'], ['make:page', 'teas/[i-d]'], ['make:page'], ['make:component', 'PriceTag'], ['make:component', 'a/b'], ['make:component'], ['make:migration', 'a b'], ['make:migration'], ['ui:add'], ['ui:add', '--all', '.', 'x'], ['ui:add', 'Nothing']])
  same((await make(...a)).code, 1, `refused: ${a.join(' ')}`);
const kit = await make('ui:add', '--all'), more = await make('ui:add', '--all');
check(kit.code === 0 && kit.out.split('Added').length === 10 && more.code === 0 && more.out.split('already there').length === 10, 'ui:add --all, also twice', kit.out + more.out);
const whole = await make('check');
check(whole.code === 0, 'all of it compiles', whole.out);
{
  const s = await serve(bare, PORT);
  same([(await ask(s, '/about')).status, (await ask(s, '/shop/price-list')).status, (await ask(s, '/teas/7')).status], [200, 200, 200], 'the new pages answer');
  await s.stop();
}
fs.chmodSync(path.join(bare, 'database/migrations'), 0o555); fs.chmodSync(path.join(bare, 'ui/pages'), 0o555);
if (process.getuid() !== 0) same([(await make('make:migration', 'x')).code, (await make('make:page', 'y')).code], [1, 1], 'a folder that nobody may write to');
fs.chmodSync(path.join(bare, 'database/migrations'), 0o755); fs.chmodSync(path.join(bare, 'ui/pages'), 0o755);

// ---------------------------------------------------------------------------------------------------------------------
// The clock and the queue
// ---------------------------------------------------------------------------------------------------------------------
same([(await make('schedule:list')).out.trim(), (await make('schedule:run')).out.trim(), (await make('queue:failed')).out.trim(), (await make('split:plan')).out.trim()], ['No scheduled tasks', 'No scheduled tasks', 'No failed jobs', 'No programs with @Service'], 'empty lists say so');
const none = '       01 WS-X               PIC X(1) VALUE SPACES.', minute = body => program('EVERY-MINUTE', none, `${body}\n           GOBACK.`, '*> @Scheduled("* * * * *")\n'), never = program('NEVER', none, '           GOBACK.', '*> @Scheduled("0 0 30 2 *")\n');
fs.writeFileSync(path.join(bare, `ui/Tasks${EXT}`), `${minute('           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS ran (x INTEGER); INSERT INTO ran VALUES (1);"')}
${program('ONE', none, `           CALL "LYN-DB-EXEC" USING
               "INSERT INTO lyn_jobs (type, payload, status, attempts, last_error, available_at, created_at, updated_at) SELECT 'breaks', '{}', 'dead', 3, 'It broke', 0, 0, 0 WHERE NOT EXISTS (SELECT 1 FROM lyn_jobs)" "[]"
           GOBACK.`, '*> @Init\n')}`);
const ran = await make('schedule:run');
check(ran.code === 0 && /^ran +.*EVERY-MINUTE$/m.test(ran.out), 'schedule:run', ran.out);
const failed = await make('queue:failed');
check(failed.code === 0 && /breaks.*3 times.*It broke/.test(failed.out), 'queue:failed', failed.out);
fs.writeFileSync(path.join(bare, `ui/Tasks${EXT}`), minute('           CALL "LYN-RPC-THROW" USING "no"') + '\n' + never);
same((await make('schedule:run')).code, 1, 'schedule:run: a task that fails');
fs.writeFileSync(path.join(bare, `ui/Tasks${EXT}`), never);
same((await make('schedule:run')).out.trim(), 'Nothing is due in this minute', 'schedule:run: nothing is due');
fs.writeFileSync(path.join(bare, `ui/Tasks${EXT}`), program('Broken', none, '           MOVE 1 TO WS-NOWHERE\n           GOBACK.'));
same([(await make('schedule:run')).code, (await make('make:crud', 'Pot', 'name:string')).code], [1, 1], 'an app that does not compile');
fs.rmSync(path.join(bare, `ui/Tasks${EXT}`));
const config = JSON.parse(fs.readFileSync(path.join(bare, 'lyn.json'), 'utf8'));
fs.writeFileSync(path.join(bare, 'lyn.json'), JSON.stringify({ ...config, database: ':memory:', pages: false }));
same([(await make('migrate')).code, (await make('queue:failed')).code, (await make('make:page', 'x')).code], [1, 1, 1], 'a database in memory, and no pages folder');

// ---------------------------------------------------------------------------------------------------------------------
// What isn't known is refused, and a folder without an app gets nothing
// ---------------------------------------------------------------------------------------------------------------------
const empty = path.join(at, 'empty');
fs.mkdirSync(empty);
for (const c of ['check', 'serve', 'dev', 'build', 'migrate', 'migrate:status', 'list', 'make:page x', 'make:component X', 'make:migration x', 'make:crud X a:int', 'ui:add Card', 'schedule:run', 'queue:work']) {
  const r = await run(c.split(' '), { cwd: empty });
  check(r.code === 1 && /There is no lyn\.json in .*empty or above: .*lyncb'? new my-app makes an app/.test(r.out), `${c} without an app`, r.out);
}
same(fs.readdirSync(empty), [], 'nothing was made there');
check(/There is no folder/.test((await run(['check', 'nowhere'], { cwd: empty })).out) && !fs.existsSync(path.join(empty, 'nowhere')), 'a folder that is not there');
for (const a of [['nosuch'], ['new', 'x', '--blog'], ['new', 'x', '--preset=blog'], ['new', 'x', '--saas', '--api'], ['new', 'x', '--saas=1'], ['new', 'x', '--preset'], ['new', 'x', 'y'], ['new'], ['new', 'x'.repeat(1100)], ['check', '--foo'], ['serve', '--port'], ['version', 'x'], ['admin:hash', 'x']]) {
  const r = await run(a, { cwd: empty });
  check(r.code === 1 && r.out.length > 10, `refused: ${a.join(' ').slice(0, 40)}`, r.out);
}
same(fs.readdirSync(empty), [], 'nothing was made there either');
const help = (await run(['help'])).out;
for (const c of 'new serve check build clear migrate migrate:rollback migrate:status make:page make:component make:migration make:crud ui:list ui:add schedule:list schedule:run queue:work queue:failed version help'.split(' ')) check(help.includes(`lyncb ${c} `), `help names ${c}`);
fs.writeFileSync(path.join(empty, 'notes.txt'), 'mine');
check((await run(['new', '.'], { cwd: empty })).out.includes('not empty (notes.txt)') && !fs.existsSync(path.join(empty, 'lyn.json')), 'new in a folder with files');
fs.rmSync(path.join(empty, 'notes.txt'));
fs.mkdirSync(path.join(empty, '.git'));
const here = await run(['new', '.', '--minimal'], { cwd: empty });
check(here.code === 0 && steps(here.out).length === 1, 'new in this folder, with only .git in it: no cd', here.out);

// The plain name when it is this program on the PATH, also by a link; another program of that name isn't it
const bin = path.join(at, 'bin'), other = path.join(at, 'other');
fs.mkdirSync(bin); fs.mkdirSync(other);
fs.symlinkSync(LYNC, path.join(bin, 'lyncb'));
fs.writeFileSync(path.join(other, 'lyncb'), '#!/bin/sh\nexit 9\n', { mode: 0o755 });
same(steps(sh('lyncb new linked --minimal', at, { PATH: `${bin}:${process.env.PATH}` }).out), ['cd linked', 'lyncb serve'], 'a link on the PATH');
check(steps(sh(`${JSON.stringify(LYNC)} new hidden --minimal`, at, { PATH: `${other}:${bin}:${process.env.PATH}` }).out)[1].startsWith('/') || LYNC.includes(' '), 'another lyncb comes first on the PATH');

// Moved with its cache, it builds again
fs.renameSync(path.join(at, 'linked'), path.join(at, 'moved'));
{
  const s = await serve(path.join(at, 'moved'), PORT);
  same((await ask(s, '/')).status, 200, 'an app that was moved');
  await s.stop();
}
// A migration that waits is named at the start
const late = path.join(at, 'late');
await run(['new', late]);
{
  const s = await serve(late, PORT);
  check(/1 migration hasn't run yet: .*lyncb'? migrate/.test(s.log), 'the server says that a migration waits', s.log);
  same((await rpc(s, `${API}registerUser`, ['Ann', 'ann@example.com', 'long enough'])).status, 400, 'and signing up fails until it has run');
  await s.stop();
}
done('A new app');
