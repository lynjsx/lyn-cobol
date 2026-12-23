// What a stranger, another site, a former member or a colleague in another window may not get.
// node tests/test_security.mjs       (numbers: the findings of 18 December 2026)
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { LYNCB, app, ask, check, done, program, rpc, run, same, serve } from './lib.mjs';

const PORT = Number(process.env.LYN_TEST_PORT || 4990);
const TOKEN = 'a-long-admin-token-of-more-than-32-characters';
const none = '       01 WS-N               PIC 9(6)    VALUE 0.';
const answer = text => `           CALL "LYN-RPC-RETURN-TEXT" USING "${text}"\n           GOBACK.`;
const fn = (name, above, text = `ran ${name}`) => program(name, none, answer(text), above);
const page = (name, above, body = `<p>SECRET-${name}</p>`) => program(name, none, `           RETURN ( ${body} ).`, above);
const endpoint = (name, above) => program(name, none, `           CALL "LYN-RES-JSON" USING "{""ran"":""${name}""}"\n           GOBACK.`, above);
const button = f => `<button onClick={CALL "${f}"}>x</button>`;
// The browser code on this page is what makes these functions callable
const CALLED = ['openOne', 'limited', 'forStaff', 'forPermission', 'forAdmin', 'signInAs', 'signOut', 'saveNote', 'typed', 'throws', 'watch', 'newPassword'];

const dir = app('security', {
  'src/pages/Index.lyncb': program('Index', none, `           RETURN ( <main>${CALLED.filter(f => !['signInAs', 'typed', 'saveNote'].includes(f)).map(button).join('')}
               <button onClick={CALL "signInAs" USING 1}>a</button><button onClick={CALL "typed" USING 1 "x"}>b</button><button onClick={CALL "saveNote" USING "x"}>c</button>
               {"src: hiddenInText"}</main> ).`),
  'src/pages/Staff.lyncb': page('Staff', '*> @Auth("staff", "admin")\n'),
  'src/pages/Members.lyncb': page('Members', '*> @Auth\n'),
  'src/pages/Reports.lyncb': page('Reports', '*> @Permission("reports.see")\n'),
  'src/pages/Busy.lyncb': page('Busy', '*> @RateLimit(3, 60)\n'),
  'src/pages/Parts.lyncb': `${page('Parts', '', '<div><p>for all</p><StaffPart /><LimitPart /></div>')}\n${page('StaffPart', '*> @Auth("staff")\n')}\n${page('LimitPart', '*> @Permission("reports.see")\n')}`,
  'src/pages/Leak.lyncb': program('Leak', `       01 WS-Q               PIC X(40)   VALUE SPACES.
       01 WS-NAME            PIC X(40)   VALUE "nobody".
       01 WS-SEEN            PIC 9(6)    VALUE 0.`, `           CALL "LYN-QUERY-GET" USING "q" WS-Q
           ADD 1 TO WS-SEEN
           CALL "LYN-DB-ONE" USING "SELECT name FROM users WHERE id = 1 AND ? = 'yes'" "[""no""]" WS-NAME
           IF WS-Q = "name" MOVE "private-name" TO WS-NAME END-IF
           RETURN ( <p>[{WS-Q}] [{WS-NAME}] [{WS-SEEN}]</p> ).`),
  'src/api.lyncb': [
    program('START-UP', `${none}\n       01 WS-HASH            PIC X(256)  VALUE SPACES.\n       01 WS-ARGS            PIC X(400)  VALUE SPACES.`, `           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS users (id INTEGER PRIMARY KEY, name TEXT, role TEXT, password_hash TEXT, api_token TEXT, email TEXT);"
           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS notes (id INTEGER PRIMARY KEY, body TEXT);"
           CALL "LYN-DB-EXEC-SCRIPT" USING "DELETE FROM users; DELETE FROM notes;"
           CALL "LYN-DB-EXEC-SCRIPT" USING "INSERT INTO users VALUES (1,'Ann','admin','HASH-ANN','TOKEN-ANN','ann@example.com'),(2,'Sam','staff','HASH-SAM','TOKEN-SAM','sam@example.com'),(3,'Mia','member','HASH-MIA','TOKEN-MIA','mia@example.com'),(4,'Rob','','HASH-ROB','','rob@example.com');"
           CALL "LYN-DB-EXEC-SCRIPT" USING "INSERT INTO notes (body) VALUES ('=HYPERLINK(1)'),('+cmd'),('-cmd'),('@SUM(1)'),('fine'),('a ""quoted"" one');"
           CALL "LYN-PERM-DEFINE-ROLE" USING "staff" "Staff"
           CALL "LYN-PERM-GRANT-ROLE" USING "staff" "reports.see"
           CALL "LYN-PERM-ASSIGN" USING "2" "staff"
           CALL "LYN-LIVE-ALLOW" USING "news" "public"
           CALL "LYN-LIVE-ALLOW" USING "staff" "auth"
           CALL "LYN-LIVE-ALLOW" USING "board" "role:admin"
           GOBACK.`, '*> @Init\n'),
    fn('openOne', '*> @Public\n'), fn('limited', '*> @Public\n*> @RateLimit(3, 60)\n'), fn('forStaff', '*> @Auth("staff")\n'),
    fn('forPermission', '*> @Permission("reports.see")\n'), fn('forAdmin', '*> @Auth("admin")\n'),
    fn('notCalled', '*> @Public\n'), fn('hiddenInText', '*> @Public\n'), fn('noAnnotation', ''),
    fn('adminList', '*> @Admin(label="People <b>", renderer="table", group="Staff")\n'), fn('aJob', '*> @Job("a_job")\n'), fn('aTask', '*> @Scheduled("0 0 1 1 *")\n'),
    program('signInAs', '       01 WS-ID              BINARY-LONG VALUE 0.\n       01 WS-ARGS            PIC X(40)   VALUE "[]".\n       01 WS-USER            PIC X(400)  VALUE SPACES.\n       01 WS-L               BINARY-DOUBLE VALUE 0.', `           CALL "LYN-RPC-ARG-INT" USING 1 WS-ID
           MOVE WS-ID TO WS-L
           CALL "LYN-JSON-ADD-INT" USING WS-ARGS WS-L
           CALL "LYN-DB-ONE" USING "SELECT * FROM users WHERE id = ?" WS-ARGS WS-USER
           CALL "LYN-AUTH-LOGIN" USING WS-USER
           CALL "LYN-RPC-RETURN-TEXT" USING "in"
           GOBACK.`, '*> @Public\n*> @Params(id: int)\n'),
    program('signOut', none, `           CALL "LYN-AUTH-LOGOUT"\n${answer('out')}`, '*> @Public\n'),
    program('newPassword', none, `           CALL "LYN-DB-EXEC" USING "UPDATE users SET password_hash = 'HASH-NEW' WHERE id = 3" "[]"\n${answer('changed')}`, '*> @Public\n'),
    program('saveNote', none, answer('saved'), '*> @Auth\n*> @Params(body: string)\n'),
    program('typed', none, answer('typed'), '*> @Public\n*> @Params(amount: int, name: string)\n'),
    program('throws', none, '           CALL "LYN-RPC-THROW" USING "No more tickets"\n           GOBACK.', '*> @Public\n'),
    program('watch', none, `           CALL "LYN-LIVE-EMIT" USING "news" "{""n"":""NEWS""}"
           CALL "LYN-LIVE-EMIT" USING "staff" "{""n"":""STAFF""}"
           CALL "LYN-LIVE-EMIT" USING "board" "{""n"":""BOARD""}"
           CALL "LYN-LIVE-EMIT" USING "unruled" "{""n"":""UNRULED""}"\n${answer('sent')}`, '*> @Public\n'),
    endpoint('API-OPEN', '*> @Endpoint(GET, "/api/open")\n'), endpoint('API-SAVE', '*> @Endpoint(POST, "/api/save")\n*> @Auth\n'),
    endpoint('API-STAFF', '*> @Endpoint(GET, "/api/staff")\n*> @Auth("staff")\n'), endpoint('API-PERM', '*> @Endpoint(GET, "/api/perm")\n*> @Permission("reports.see")\n'),
    endpoint('API-BUSY', '*> @Endpoint(GET, "/api/busy")\n*> @RateLimit(3, 60)\n'),
  ].join('\n'),
}, { auth: { table: 'users' } });

const sql = (...q) => run(['-batch', path.join(dir, 'data/app.sqlite'), '.timeout 5000', ...q], { bin: 'sqlite3' });
const isLogin = r => r.status === 200 && r.text.includes('id="admin-login-form"') && !r.text.includes('id="admin-main"');
const isConsole = r => r.status === 200 && r.text.includes('id="admin-main"') && !r.text.includes('id="admin-login-form"');
const as = async (s, id) => { const r = await rpc(s, 'signInAs', [id]); if (r.status !== 200) throw new Error(`signInAs: ${r.text}`); return r.cookie; };
const CROSS = [['another Origin', { Origin: 'https://evil.example' }], ['Origin null', { Origin: 'null' }], ['Sec-Fetch-Site cross-site', { 'Sec-Fetch-Site': 'cross-site' }], ['Sec-Fetch-Site same-site', { 'Sec-Fetch-Site': 'same-site' }]];

let s = await serve(dir, PORT, { env: { LYN_JOBS: 'off', LYN_ENV: 'development' } });
try {
  // S1
  const first = await ask(s, '/leak?q=name');
  check(first.text.includes('[name] [private-name] [1]'), 'S1: the first visitor', first.text);
  const second = await ask(s, '/leak');
  check(second.text.includes('[] [nobody] [1]') || second.text.includes('[] [] [1]'), 'S1: nothing of the first visitor is left for the second, also when the query finds no row', second.text.match(/<p>.*<\/p>/)?.[0]);

  // S2
  same((await rpc(s, 'openOne')).json, { ok: true, result: 'ran openOne' }, 'S2: a function that browser code calls answers');
  const unknown = await rpc(s, 'no-such-function');
  check(unknown.status === 404 && !unknown.text.includes('no-such-function'), 'S2: the 404 does not repeat the name', unknown.text);
  const ann = await as(s, 1);
  for (const f of ['notCalled', 'hiddenInText', 'noAnnotation', 'adminList', 'aJob', 'aTask', 'START-UP', 'START_UP', 'Index', 'API-OPEN', 'openone', 'OPENONE', 'LYN-DB-EXEC-SCRIPT', '', '__proto__'])
    for (const cookie of ['', ann]) {
      const r = await rpc(s, f, [], cookie);
      same([r.status, r.text], [404, unknown.text], `S2: ${f || 'no name'} gets the same 404${cookie ? ', also for an administrator' : ''}`);
    }
  const batch = await ask(s, '/_lyn/rpc', { method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Lyn-Rpc': '1' }, body: JSON.stringify({ batch: [{ fn: 'adminList', args: [] }, { fn: 'openOne', args: [] }] }) });
  same(batch.json?.results?.map(r => r.ok), [false, true], 'S2: nor in a batch');
  check((await ask(s, '/_lyn/rpc', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"fn":"openOne","args":[]}' })).status === 403, 'S2: RPC needs its header');
  check((await ask(s, '/_lyn/rpc', { method: 'POST', headers: { 'Content-Type': 'text/plain', 'X-Lyn-Rpc': '1' }, body: '{"fn":"openOne","args":[]}' })).status === 415, 'S2: and its content type');
  for (const [args, want] of [[[1, 'x'], 200], [['1', 'x'], 422], [[1.5, 'x'], 422], [[1], 422], [[1, 'x', 2], 422], [[null, 'x'], 422], [[{}, []], 422]]) same((await rpc(s, 'typed', args)).status, want, `S2: typed(${JSON.stringify(args)})`);
  const thrown = await rpc(s, 'throws');
  same([thrown.status, thrown.json.error], [400, 'No more tickets'], 'S2: what a function throws is what the browser hears');

  // S5: guards, at every door
  const sam = await as(s, 2), mia = await as(s, 3), rob = await as(s, 4);
  for (const [f, who] of [['forStaff', { guest: 401, member: 403, norole: 403, admin: 403, staff: 200 }], ['forPermission', { guest: 401, member: 403, norole: 403, staff: 200 }], ['forAdmin', { guest: 401, member: 403, staff: 403, admin: 200 }]])
    for (const [w, want] of Object.entries(who)) same((await rpc(s, f, [], { guest: '', member: mia, norole: rob, staff: sam, admin: ann }[w])).status, want, `S5: ${f} for a ${w}`);
  for (const [url, who] of [['/staff', [401, 403, 200]], ['/members', [401, 200, 200]], ['/reports', [401, 403, 200]], ['/api/staff', [401, 403, 200]], ['/api/perm', [401, 403, 200]]])
    for (const [i, cookie] of ['', mia, sam].entries()) {
      const r = await ask(s, url, { headers: cookie ? { Cookie: cookie } : {} });
      same(r.status, who[i], `S5: ${url} for ${['a guest', 'a member', 'staff'][i]}`);
      check(r.text.includes('SECRET') || r.text.includes('ran') ? who[i] === 200 : who[i] !== 200, `S5: ${url} shows ${who[i] === 200 ? 'it' : 'nothing'}`);
    }
  for (const [who, cookie, shown] of [['a guest', '', 0], ['a member', mia, 0], ['staff', sam, 2]]) {
    const r = await ask(s, '/parts', { headers: cookie ? { Cookie: cookie } : {} });
    same([(r.text.match(/SECRET/g) || []).length, r.text.includes('for all')], [shown, true], `S5: guarded components inside a page for ${who}`);
  }
  for (const [what, go] of [['a page', () => ask(s, '/busy')], ['an endpoint', () => ask(s, '/api/busy')], ['a function', () => rpc(s, 'limited')]]) {
    const got = [];
    let last;
    for (let i = 0; i < 4; i++) got.push((last = await go()).status);
    same(got, [200, 200, 200, 429], `S5: @RateLimit on ${what}`);
    check(Number(last.headers['retry-after']) > 0, `S5: ${what} says when to come back`, last.headers);
  }
  same((await ask(s, '/busy', { headers: { 'X-Forwarded-For': '9.9.9.9' } })).status, 429, 'S5: a made-up address does not start a new count');

  // S4
  await rpc(s, 'watch');
  const live = (channels, cookie = '') => ask(s, `/_lyn/live?channels=${channels}`, { headers: cookie ? { Cookie: cookie } : {} });
  const both = await live('news,staff', mia);
  check(both.status === 200 && both.text.includes('NEWS') && both.text.includes('STAFF') && !/BOARD|UNRULED/.test(both.text), 'S4: two channels give the events of those two', both.text);
  for (const [c, cookie, want] of [['news', '', 200], ['staff', '', 403], ['news,staff', '', 403], ['board', mia, 403], ['news,board', mia, 403], ['board', ann, 200], ['unruled', ann, 403], ['*', ann, 403], ['', '', 400], ['news,,', '', 403], [Array(40).fill('news').join(','), '', 400]])
    same((await live(c, cookie)).status, want, `S4: channels "${c.slice(0, 30)}" for ${cookie === ann ? 'an administrator' : cookie ? 'a member' : 'a guest'}`);

  // S6
  for (const [what, h] of CROSS) {
    same((await ask(s, '/api/save', { method: 'POST', headers: { Cookie: mia, 'Content-Type': 'application/x-www-form-urlencoded', ...h }, body: 'a=1' })).status, 403, `S6: a form on another site, ${what}`);
    same((await rpc(s, 'openOne', [], mia, h)).status, 403, `S6: RPC from another site, ${what}`);
  }
  same((await ask(s, '/api/save', { method: 'POST', headers: { Cookie: mia, Origin: s.base, 'Sec-Fetch-Site': 'same-origin' }, body: 'a=1' })).status, 200, 'S6: our own form works');
  same((await ask(s, '/api/save', { headers: { Cookie: mia } })).status, 405, 'S6: and not with GET');
  check(/HttpOnly/i.test((await rpc(s, 'signInAs', [3])).headers['set-cookie']?.join()) && /SameSite=Lax/i.test((await rpc(s, 'signInAs', [3])).headers['set-cookie']?.join()), 'S6: the cookie is HttpOnly and SameSite');

  // S7
  const canSave = async cookie => (await rpc(s, 'saveNote', ['x'], cookie)).status;
  const one = await as(s, 3), other = await as(s, 3);
  check(one !== other, 'S7: every sign-in has its own session');
  // (what it says, not its signature: that is random, and now and then has any three letters)
  const says = JSON.parse(Buffer.from(one.split(/[=.]/)[1], 'base64url').toString());
  same(Object.keys(says).sort().join(), '_exp,_sid', 'S7: the cookie holds a session number and its end, no account');
  check(/^[0-9a-f]{64}$/.test(says._sid) && Number.isInteger(says._exp), 'S7: and neither tells who it is', JSON.stringify(says));
  same([await canSave(one), await canSave(other)], [200, 200], 'S7: both work');
  await rpc(s, 'signOut', [], one);
  same([await canSave(one), await canSave(other)], [401, 200], 'S7: a copy of the cookie ends with sign-out, the other session does not');
  for (const bad of [other.slice(0, -2) + (other.endsWith('A') ? 'BB' : 'AA'), other.replace(/=.*/, '=x'), other.replace(/=.*/, '=' + 'a'.repeat(5000))]) same(await canSave(bad), 401, 'S7: a changed cookie is nothing');
  await rpc(s, 'newPassword');
  same(await canSave(other), 401, 'S7: a changed password ends the sessions made with the old one');
  const sam2 = await as(s, 2);
  same((await rpc(s, 'forStaff', [], sam2)).status, 200, 'S7: staff before');
  await sql("UPDATE users SET role='member' WHERE id=2");
  same((await rpc(s, 'forStaff', [], sam2)).status, 403, 'S7: a demoted account loses its role at once');
  await sql('DELETE FROM users WHERE id=2');
  same(await canSave(sam2), 401, 'S7: a deleted account is signed out');
  const late = await as(s, 4);
  await sql(`UPDATE lyn_sessions SET seen=seen-${11 * 3600}`);
  same(await canSave(late), 200, 'S7: eleven hours without a visit is fine');
  await sql(`UPDATE lyn_sessions SET seen=seen-${13 * 3600}`);
  same(await canSave(late), 401, 'S7: twelve hours without a visit ends a session');
  const old = await as(s, 4);
  await sql(`UPDATE lyn_sessions SET born=born-${6 * 86400}`);
  same(await canSave(old), 200, 'S7: six days after signing in is fine');
  await sql(`UPDATE lyn_sessions SET born=born-${86400 + 60}`);
  same(await canSave(old), 401, 'S7: after seven days every session ends');
  const last = await as(s, 4);
  check(!(await sql('SELECT * FROM lyn_sessions')).out.includes(last.split('=')[1].split('.')[0]), 'S7: the database does not hold the cookie itself');

  // S3 and S8, development: the app has accounts, so the console asks for an administrator, from this computer only
  const admin = (url, headers = {}, more = {}) => ask(s, url, { headers, ...more });
  const post = (what, body, headers = {}) => admin(`/_lyn/admin/api/${what}`, { 'X-Lyn-Admin': '1', 'Content-Type': 'application/json', ...headers }, { method: 'POST', body: typeof body === 'string' ? body : JSON.stringify(body) });
  const guestPage = await admin('/_lyn/admin');
  check(isLogin(guestPage) && !guestPage.text.includes('adminList'), 'S3: in development, with accounts, a guest gets the sign-in page and nothing of the console', guestPage.text.slice(0, 200));
  check(guestPage.text.includes('"name":"Ann"') && !/"name":"(Sam|Mia|Rob)"/.test(guestPage.text), 'S3: its quick sign-in lists the administrators only', guestPage.text.match(/devAccounts.{0,200}/)?.[0]);
  // A tunnel on this computer (ngrok, cloudflared, ssh -L to a proxy...) connects from 127.0.0.1 for anyone on the internet:
  // every header that names the visitor must name this computer too, in any spelling
  const TUNNELS = [...['X-Forwarded-For', 'X-Real-IP', 'CF-Connecting-IP', 'True-Client-IP', 'X-Client-IP', 'X-Cluster-Client-IP', 'Fly-Client-IP'].map(h => [`through a tunnel (${h})`, { [h]: '203.0.113.7' }]),
    ['through a tunnel (Forwarded)', { Forwarded: 'for=203.0.113.7;proto=https' }], ['through a tunnel (X_Forwarded_For)', { X_Forwarded_For: '203.0.113.7' }],
    ['through a tunnel (X.Real.IP)', { 'X.Real.IP': '203.0.113.7' }], ['a proxy that names this computer, then another', { 'X-Forwarded-For': '127.0.0.1, 203.0.113.7' }],
    ['a hop that hides the address', { 'X-Forwarded-For': 'unknown' }], ['a hop that is not an address', { 'X-Forwarded-For': '127.1' }], ['Forwarded with an open quote', { Forwarded: 'for="127.0.0.1:;for=203.0.113.7' }],
    ['the tunnel\'s own name in X-Forwarded-Host', { 'X-Forwarded-Host': 'abc.trycloudflare.com' }]];
  const strangers = [['a foreign Host', { Host: 'evil.example' }], ['a Host that only begins right', { Host: '127.0.0.1.evil.example' }], ...CROSS, ...TUNNELS];
  for (const url of ['/_lyn/admin', '/_lyn/admin/login', '/_lyn/admin/api/schema', '/_lyn/admin/api/rbac', '/_lyn/studio', '/_lyn/studio/api/db/rows?table=users', '/_lyn/studio/api/overview', '/_lyn/hmr'])
    for (const [what, h] of strangers) same((await admin(url, h)).status, 403, `S3: ${url} with ${what}`);
  for (const [what, h] of strangers) {
    const r = await post('dev-login', { id: 1 }, h);
    check(r.status === 403 && !r.cookie, `S3: dev-login with ${what}`, `${r.status} ${r.cookie}`);
  }
  for (const [body, want, what] of [[{}, 422, 'no id'], [{ id: 3 }, 403, 'a member'], [{ id: 4 }, 403, 'an account without a role'], [{ id: '99' }, 403, 'nobody'], [{ id: [1] }, 422, 'a list'], ['{', 400, 'broken JSON'], ['[1]', 400, 'a list as the body'], ['"1"', 400, 'a text as the body']])
    same((await post('dev-login', body)).status, want, `S3: dev-login with ${what}`);
  same((await post('dev-login', { id: 1 }, { 'X-Lyn-Admin': '' })).status, 403, 'S3: dev-login needs the header');
  // a proxy on this computer for a browser on this computer: only loopback addresses, the same Host
  same((await admin('/_lyn/studio/api/overview', { 'X-Lyn-Studio': '1', 'X-Forwarded-For': '127.0.0.1', 'X-Real-IP': '::1', Forwarded: 'for="[::1]:4711"', 'X-Forwarded-Host': `127.0.0.1:${PORT}` })).status, 200, 'S3: a local proxy for a local browser is this computer');
  // the attacker behind a tunnel whose name is allowed: its Host, its addresses, a matching https Origin
  const tunnel = { Host: 'abc.ngrok-free.app', 'X-Forwarded-For': '203.0.113.7', 'X-Forwarded-Proto': 'https', Origin: 'https://abc.ngrok-free.app', 'Sec-Fetch-Site': 'same-origin' };
  for (const [what, h] of [['the tunnel', tunnel], ['the tunnel with Host rewritten to localhost', { ...tunnel, Host: `localhost:${PORT}`, 'X-Forwarded-Host': 'abc.ngrok-free.app', Origin: `http://localhost:${PORT}` }]]) {
    const r = await post('dev-login', { id: 1 }, h);
    check(r.status === 403 && !r.cookie, `S3: no quick sign-in for the attacker behind ${what}`, `${r.status} ${r.text}`);
  }
  // raw requests: what fetch and http.request won't send (repeated lines, bytes that aren't UTF-8)
  const raw = (head, body = '', host = '127.0.0.1') => new Promise((done, fail) => {
    const c = net.connect(PORT, host, () => c.end(Buffer.from(head.join('\r\n') + '\r\n\r\n' + body, 'latin1')));
    let got = '';
    c.on('data', d => got += d.toString('latin1'));
    c.on('end', () => done({ status: Number(got.split(' ')[1]) || 0, head: got.split('\r\n\r\n')[0], text: got }));
    c.on('error', fail);
    c.setTimeout(15000, () => c.destroy(new Error('no answer')));
  });
  const HOST = `Host: 127.0.0.1:${PORT}`;
  for (const [what, lines] of [
    ['X-Forwarded-For twice, the second remote', [HOST, 'X-Forwarded-For: 127.0.0.1', 'X-Forwarded-For: 203.0.113.7']],
    ['X-Real-IP twice, the second remote', [HOST, 'X-Real-IP: ::1', 'X-Real-IP: 203.0.113.7']],
    ['Forwarded twice, the second remote', [HOST, 'Forwarded: for=127.0.0.1', 'Forwarded: for=203.0.113.7']],
    ['an odd spelling (x_forwarded_for)', [HOST, 'x_forwarded_for: 203.0.113.7']],
    ['an odd spelling (CF.Connecting.IP)', [HOST, 'CF.Connecting.IP: 203.0.113.7']],
    ['an IPv6 hop with a port', [HOST, 'X-Forwarded-For: [2001:db8::1]:443']],
    ['a Host that is not UTF-8', [`Host: 127.0.0.1\xff\xfe:${PORT}`]],
    ['an Origin that is not UTF-8', [HOST, 'Origin: http://127.0.0.1\xff']],
    ['a Sec-Fetch-Site that is not UTF-8', [HOST, 'Sec-Fetch-Site: same\xe9origin']],
  ]) for (const url of ['/_lyn/studio/api/overview', '/_lyn/admin/login', '/_lyn/admin/api/dev-login']) {
    const isPost = url.endsWith('dev-login');
    const head = [`${isPost ? 'POST' : 'GET'} ${url} HTTP/1.1`, ...lines, 'X-Lyn-Admin: 1', 'X-Lyn-Studio: 1', 'Connection: close', ...(isPost ? ['Content-Type: application/json', 'Content-Length: 8'] : [])];
    const r = await raw(head, isPost ? '{"id":1}' : '');
    check([400, 403].includes(r.status) && !/set-cookie/i.test(r.head), `S3: ${url}, ${what}: refused, not a 500 or a session`, r.text.slice(0, 200));
  }
  // the same requests without the odd part are answered: the refusals above are the rule's, not the server's
  same((await raw([`GET /_lyn/studio/api/overview HTTP/1.1`, HOST, 'X-Forwarded-For: 127.0.0.1', 'X-Forwarded-For: ::1', 'X-Lyn-Studio: 1', 'Connection: close'])).status, 200, 'S3: X-Forwarded-For twice, both this computer: answered');
  // a computer on the same network, the server listening on every address (--host 0.0.0.0)
  const lan = Object.values(os.networkInterfaces()).flat().find(a => a && a.family === 'IPv4' && !a.internal)?.address;
  if (!lan) console.log('  (skipped: this computer has no network address besides loopback)');
  else {
    const wide = await serve(dir, PORT + 3, { args: ['--host', '0.0.0.0'], env: { LYN_JOBS: 'off', LYN_ENV: 'development' } });
    try {
      const from = (url, method = 'GET', body) => new Promise((done, fail) => {
        const c = net.connect(PORT + 3, lan, () => c.end(`${method} ${url} HTTP/1.1\r\nHost: localhost:${PORT + 3}\r\nX-Lyn-Admin: 1\r\nX-Lyn-Studio: 1\r\nConnection: close\r\n` +
          (body ? `Content-Type: application/json\r\nContent-Length: ${body.length}\r\n\r\n${body}` : '\r\n')));
        let got = '';
        c.on('data', d => got += d);
        c.on('end', () => done({ status: Number(got.split(' ')[1]) || 0, text: got }));
        c.on('error', fail);
      });
      for (const url of ['/_lyn/studio', '/_lyn/studio/api/overview', '/_lyn/admin', '/_lyn/admin/login', '/_lyn/admin/api/schema'])
        same((await from(url)).status, 403, `S3: ${url} from the network address ${lan}, Host localhost`);
      const r = await from('/_lyn/admin/api/dev-login', 'POST', '{"id":1}');
      check(r.status === 403 && !/set-cookie/i.test(r.text), 'S3: no quick sign-in from the network address', r.text.slice(0, 200));
      same((await ask(wide, '/_lyn/studio/api/overview', { headers: { 'X-Lyn-Studio': '1' } })).status, 200, 'S3: the same server from 127.0.0.1: Studio answers');
    } finally { await wide.stop(); }
  }
  const devAnn = await post('dev-login', { id: '1' });
  check(devAnn.status === 200 && devAnn.cookie && devAnn.json?.user?.name === 'Ann', 'S3: dev-login as an administrator', devAnn.text);
  const annIn = devAnn.cookie;
  same((await rpc(s, 'forAdmin', [], annIn)).status, 200, 'S3: and signs in to the app too');
  for (const [who, cookie] of [['a guest', ''], ['a member of the app', mia], ['an administrator signed in to the app only', ann]]) {
    check(isLogin(await admin('/_lyn/admin', { Cookie: cookie })), `S3: ${who} gets the sign-in page`);
    same((await admin('/_lyn/admin/api/schema', { Cookie: cookie, 'X-Lyn-Admin': '1' })).status, 401, `S3: and no schema for ${who}`);
  }
  const inside = await admin('/_lyn/admin', { Cookie: annIn });
  check(isConsole(inside) && inside.headers['cache-control'] === 'no-store' && inside.headers['x-frame-options'] === 'DENY' && /frame-ancestors 'none'/.test(inside.headers['content-security-policy'] || ''), 'S3: the console, not to be framed or kept', inside.headers);
  const schema = (await admin('/_lyn/admin/api/schema', { Cookie: annIn, 'X-Lyn-Admin': '1' })).json;
  check(schema?.loggedIn === true && schema.user?.name === 'Ann' && schema.items.some(i => i.id === 'admin_rpc:adminList' && i.title === 'People <b>' && i.group === 'Staff'), 'S3: the schema for the administrator', JSON.stringify(schema).slice(0, 300));
  same((await admin('/_lyn/admin/api/schema', { Cookie: annIn })).status, 403, 'S8: the API needs its header');
  for (const [what, h] of CROSS) same((await post('invoke', { id: 'admin_rpc:adminList', args: {} }, { Cookie: annIn, ...h })).status, 403, `S8: invoke from another site, ${what}`);
  same((await post('invoke', { id: 'admin_rpc:adminList', args: {} }, { Cookie: annIn })).json?.result, 'ran adminList', 'S8: invoke runs an @Admin program');
  for (const id of ['admin_rpc:openOne', 'rpc:notCalled', 'admin_rpc:START-UP', 'admin_rpc:LYN-DB-EXEC-SCRIPT', 'admin_rpc:ADMINLIST'])
    same((await post('invoke', { id, args: {} }, { Cookie: annIn })).status, 404, `S8: invoke reaches only what the console lists, not ${id}`);
  await sql("UPDATE users SET role='member' WHERE id=1");
  check(isLogin(await admin('/_lyn/admin', { Cookie: annIn })), 'S3: a demoted administrator is out of the console at once');
  await sql("UPDATE users SET role='admin' WHERE id=1");

  // The profiler, through the real server: forms and multipart as the server reads them, text cut off, arguments by position
  same((await ask(s, '/_lyn/studio/api/profiler/clear', { method: 'POST', headers: { 'X-Lyn-Studio': '1' } })).status, 200, 'S9: profiler/clear');
  const form = 'email=a%40b.example&password=form-secret-1&confirm=form-secret-1';
  await ask(s, '/api/open', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded', 'Content-Length': form.length }, body: form });
  const multipart = '--XyZ\r\nContent-Disposition: form-data; name="api_key"\r\n\r\nmulti-secret-2\r\n--XyZ\r\nContent-Disposition: form-data; name="note"\r\n\r\nplain-note\r\n--XyZ--\r\n';
  await ask(s, '/api/open', { method: 'POST', headers: { 'Content-Type': 'multipart/form-data; boundary=XyZ', 'Content-Length': multipart.length }, body: multipart });
  await ask(s, '/api/open', { method: 'POST', headers: { 'Content-Type': 'text/plain' }, body: '{"user":"ann","password":"text-secret-3' });
  await rpc(s, 'no-such-function', ['rpc-secret-4', 5]);
  await ask(s, '/api/open?token=query-secret-5&q=visible-query', { headers: { Referer: `http://127.0.0.1:${PORT}/from?access_token=ref-secret-6`, 'X-Api-Key': 'hdr-secret-7' } });
  const prof = await ask(s, '/_lyn/studio/api/profiler');
  check(prof.status === 200 && prof.json?.entries?.length === 5, 'S9: the profiler kept the 5 requests', prof.text.slice(0, 300));
  for (const secret of ['form-secret-1', 'multi-secret-2', 'text-secret-3', 'rpc-secret-4', 'query-secret-5', 'ref-secret-6', 'hdr-secret-7'])
    check(!prof.text.includes(secret), `S9: ${secret} is nowhere in what Studio shows`);
  check(['a@b.example', 'plain-note', 'visible-query'].every(t => prof.text.includes(t)), 'S9: what is not secret is there');
  const bodies = (prof.json?.entries || []).map(e => e.params?.body);
  same(bodies[4], { email: 'a@b.example', password: '••••••••', confirm: '••••••••' }, 'S9: a form: its fields, a repeated secret too');
  same(bodies[3], { api_key: '••••••••', note: 'plain-note' }, 'S9: multipart: its fields');
  same(bodies[2], '{"user":"ann","password":••••••••', 'S9: JSON cut off: text without the secret');
  same(bodies[1], { fn: 'no-such-function', args: ['••••••••', 5] }, 'S9: a function that is not there: its text arguments hidden');
} finally { await s.stop(); }

// ---- production ----
const PROD = { LYN_ENV: 'production', LYN_JOBS: 'off' };
const refused = await run(['serve', dir, '--port', String(PORT)], { env: { ...PROD, APP_KEY: '' } });
check(refused.code !== 0 && /APP_KEY/.test(refused.out), 'S7: production does not start without a key', refused.out);
const weak = await run(['serve', dir, '--port', String(PORT)], { env: { ...PROD, APP_KEY: 'dev-secret' } });
check(weak.code !== 0 && /APP_KEY/.test(weak.out), 'S7: nor with a short one', weak.out);
// Ann and Sam get real passwords, for the console's sign-in with the users table
const PW = 'ann-password-1';
const hashOf = pw => /'(.*)'/.exec(spawnSync(LYNCB, ['admin:hash'], { input: `${pw}\n` }).stdout.toString())[1];
s = await serve(dir, PORT, { env: { ...PROD, APP_KEY: 'k'.repeat(48), LYN_ADMIN_TOKEN: TOKEN } });
try {
  await sql(`UPDATE users SET password_hash='${hashOf(PW)}' WHERE id IN (1, 2)`); // (after @Init, which fills the table)
  const enter = (body, headers = {}) => ask(s, '/_lyn/admin/api/login', { method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Lyn-Admin': '1', ...headers }, body: JSON.stringify(body) });
  check(isLogin(await ask(s, '/_lyn/admin')), 'S3: in production a guest gets the sign-in page');
  check(!(await ask(s, '/_lyn/admin')).text.includes('"name":"Ann"'), 'S3: and no quick sign-in');
  for (const url of ['/_lyn/admin/api/schema', '/_lyn/admin/api/rbac', '/_lyn/admin/api/docs']) same((await ask(s, url, { headers: { 'X-Lyn-Admin': '1' } })).status, 401, `S3: ${url} in production`);
  for (const url of ['/_lyn/studio', '/_lyn/studio/api/db/rows?table=users', '/_lyn/studio/api/overview']) same((await ask(s, url)).status, 404, `S3: ${url} is not there in production`);
  same((await ask(s, '/_lyn/hmr')).status, 403, 'S3: nor reloading');
  same((await ask(s, '/_lyn/admin/api/dev-login', { method: 'POST', headers: { 'X-Lyn-Admin': '1', 'Content-Type': 'application/json' }, body: '{"id":1}' })).status, 403, 'S3: dev-login in production');
  check(isConsole(await ask(s, '/_lyn/admin', { headers: { 'X-Lyn-Admin-Token': TOKEN } })), 'S8: the token opens the console');
  same((await ask(s, '/_lyn/admin/api/invoke', { method: 'POST', headers: { 'X-Lyn-Admin-Token': TOKEN, 'X-Lyn-Admin': '1', 'Content-Type': 'application/json' }, body: '{"id":"admin_rpc:adminList"}' })).json?.result, 'ran adminList', 'S8: and its API');
  for (const t of ['', TOKEN.slice(0, -1), TOKEN + 'x', TOKEN.toUpperCase()]) check(isLogin(await ask(s, '/_lyn/admin', { headers: { 'X-Lyn-Admin-Token': t } })), 'S8: another token does not');
  check(isLogin(await ask(s, '/_lyn/admin', { headers: { Cookie: await as(s, 1) } })), 'S3: signed in to the app is not signed in to the console');
  same((await enter({ email: 'ann@example.com', password: PW + 'x' })).json?.error, 'Invalid email/username or password.', 'S3: a wrong password');
  same((await enter({ email: 'nobody@example.com', password: PW })).status, 401, 'S3: an unknown account');
  same((await enter({ email: 'sam@example.com', password: PW })).status, 403, 'S3: an account that is not an administrator');
  for (const body of [{}, { email: 'ann@example.com' }, { email: 'ann@example.com', password: '' }, { email: ['ann@example.com'], password: [PW] }, { email: 'a'.repeat(400), password: PW }])
    same((await enter(body)).status, 422, `S3: sign-in with ${JSON.stringify(body).slice(0, 60)}`);
  const annLogin = await enter({ email: 'ANN@example.com', password: PW });
  check(annLogin.status === 200 && annLogin.cookie && annLogin.json?.user?.name === 'Ann', 'S3: an administrator of the users table signs in', annLogin.text);
  check(isConsole(await ask(s, '/_lyn/admin', { headers: { Cookie: annLogin.cookie } })), 'S3: and gets the console');
  same((await rpc(s, 'forAdmin', [], annLogin.cookie)).status, 200, 'S3: and is signed in to the app');
  await sql(`UPDATE users SET password_hash='${hashOf(PW + '2')}' WHERE id = 1`);
  check(isLogin(await ask(s, '/_lyn/admin', { headers: { Cookie: annLogin.cookie } })), 'S3: a new password ends the console session');
  const r = await rpc(s, 'signInAs', [3]);
  check(/Secure/i.test(r.headers['set-cookie']?.join()) && /__Host-|Secure/i.test(r.headers['set-cookie']?.join()), 'S7: the cookie is Secure in production');
  const home = await ask(s, '/');
  check(!/hmr|nav\.js/.test(home.text) && home.headers['strict-transport-security'] && home.headers['x-content-type-options'] === 'nosniff' && home.headers['x-frame-options'] === 'DENY', 'S3: no development code on a page, and the security headers', home.headers);
} finally { await s.stop(); }
// The account of the settings
const PASSWORD = 'a-password-from-the-settings';
const enter = (s, body, headers = {}, what = 'login') => ask(s, `/_lyn/admin/api/${what}`, { method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Lyn-Admin': '1', ...headers }, body: JSON.stringify(body) });
s = await serve(dir, PORT, { env: { ...PROD, APP_KEY: 'k'.repeat(48), LYN_ADMIN_USER: 'boss', LYN_ADMIN_PASSWORD: PASSWORD } });
let bossCookie;
try {
  const guest = await ask(s, '/_lyn/admin');
  check(isLogin(guest) && !guest.text.includes('adminList'), 'S3: a guest gets the sign-in page and nothing of the console', guest.text.slice(0, 300));
  for (const url of ['/_lyn/admin/api/schema', '/_lyn/admin/api/rbac']) same((await ask(s, url, { headers: { 'X-Lyn-Admin': '1' } })).status, 401, `S3: ${url} without signing in`);
  same((await ask(s, '/_lyn/admin/api/login')).status, 403, 'S3: api/login without its header');
  for (const [body, want] of [[{}, 422], [{ username: 'boss' }, 422], [{ username: 'boss', password: '' }, 422], [{ username: 'boss', password: PASSWORD + 'x' }, 401], [{ username: 'admin', password: PASSWORD }, 401], [{ username: ['boss'], password: [PASSWORD] }, 422]]) {
    const r = await enter(s, body);
    check(r.status === want && (want !== 401 || r.json?.error === 'Invalid email/username or password.'), `S3: sign-in with ${JSON.stringify(body)}`, `${r.status} ${r.text}`);
  }
  const right = { username: 'boss', password: PASSWORD };
  same([(await enter(s, right, { 'X-Lyn-Admin': '' })).status, (await enter(s, right, { Origin: 'https://evil.example' })).status], [403, 403], 'S3: sign-in needs the header and this site');
  const own = await enter(s, right, { Cookie: guest.cookie });
  bossCookie = own.cookie;
  check(own.status === 200 && bossCookie && bossCookie !== guest.cookie, 'S3: the right password gives a new session', own.text);
  const inside = await ask(s, '/_lyn/admin', { headers: { Cookie: bossCookie } });
  check(isConsole(inside) && inside.headers['cache-control'] === 'no-store', 'S3: and the console', inside.text.slice(0, 300));
  same((await ask(s, '/_lyn/admin/api/invoke', { method: 'POST', headers: { Cookie: bossCookie, 'X-Lyn-Admin': '1', 'Content-Type': 'application/json' }, body: '{"id":"admin_rpc:adminList","args":{}}' })).json?.result, 'ran adminList', 'S3: whose programs answer');
  same([(await rpc(s, 'forAdmin', [], bossCookie)).status, (await ask(s, '/_lyn/studio', { headers: { Cookie: bossCookie } })).status], [401, 404], 'S3: the account is nobody in the app, and Studio stays off');
  let many; for (let i = 0; i < 12 && many?.status !== 429; i++) many = await enter(s, { username: 'boss', password: 'guess-guess' });
  check(many.status === 429 && many.headers['retry-after'], 'S3: guessing is slowed down', many.text);
  const out = await enter(s, {}, { Cookie: bossCookie }, 'logout');
  check(out.status === 200 && isLogin(await ask(s, '/_lyn/admin', { headers: { Cookie: bossCookie } })) && isLogin(await ask(s, '/_lyn/admin', { headers: { Cookie: out.cookie || bossCookie } })), 'S3: signing out ends it');
} finally { await s.stop(); }
// Two servers with other settings: a new password ends the session, and a short one is none at all
s = await serve(dir, PORT, { env: { ...PROD, APP_KEY: 'k'.repeat(48), LYN_ADMIN_PASSWORD: PASSWORD } });
try { bossCookie = (await enter(s, { username: 'admin', password: PASSWORD })).cookie; check(isConsole(await ask(s, '/_lyn/admin', { headers: { Cookie: bossCookie } })), 'S3: the name is admin when none is set'); } finally { await s.stop(); }
s = await serve(dir, PORT, { env: { ...PROD, APP_KEY: 'k'.repeat(48), LYN_ADMIN_PASSWORD: PASSWORD + '2' } });
try { check(isLogin(await ask(s, '/_lyn/admin', { headers: { Cookie: bossCookie } })), 'S3: another password ends the session'); } finally { await s.stop(); }
s = await serve(dir, PORT, { env: { ...PROD, APP_KEY: 'k'.repeat(48), LYN_ADMIN_PASSWORD: 'short' } });
try { same([isLogin(await ask(s, '/_lyn/admin')), (await enter(s, { username: 'admin', password: 'short' })).status], [true, 401], 'S3: a password under 10 characters opens nothing'); } finally { await s.stop(); }

const short = await serve(dir, PORT, { env: { ...PROD, APP_KEY: 'k'.repeat(48), LYN_ADMIN_TOKEN: 'short' } });
try { check(isLogin(await ask(short, '/_lyn/admin', { headers: { 'X-Lyn-Admin-Token': 'short' } })), 'S8: a short token never opens it'); } finally { await short.stop(); }

// Behind a web server of its own the visitor's address counts, not that server's. Whoever has a network of IPv6 addresses
// counts once, and what the visitor writes into the header themselves is nobody's address (S5)
s = await serve(dir, PORT, { env: { TRUSTED_PROXIES: '127.0.0.1' } });
try {
  const from = async (...hops) => (await ask(s, '/busy', { headers: { 'X-Forwarded-For': hops.join(', ') } })).status;
  const four = async f => { const got = []; for (let i = 1; i < 5; i++) got.push(await f(i)); return got; };
  same([await four(() => from('203.0.113.7')), await from('203.0.113.8')], [[200, 200, 200, 429], 200], 'S5: each visitor behind the web server has a count');
  same([await four(i => from(`2001:db8:0:1:${i}::1`)), await from('2001:db8:0:2::1')], [[200, 200, 200, 429], 200], 'S5: other addresses of one IPv6 network are the same visitor');
  same(await four(i => from(`198.51.100.${i}`, '203.0.113.9')), [200, 200, 200, 429], 'S5: made-up addresses before the real one start no new count');
  same(await four(i => from(`203.0.113.10:${4000 + i}`)), [200, 200, 200, 429], 'S5: nor does another port');
} finally { await s.stop(); }

// ---- files that may not be served ----
fs.mkdirSync(path.join(dir, 'public'), { recursive: true });
fs.writeFileSync(path.join(dir, '.env'), 'SECRET_IN_ENV=1\n');
fs.writeFileSync(path.join(dir, 'public/.hidden'), 'HIDDEN');
fs.writeFileSync(path.join(dir, 'public/ok.txt'), 'OK');
fs.symlinkSync(path.join(dir, '.env'), path.join(dir, 'public/link.txt'));
s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  same((await ask(s, '/ok.txt')).text, 'OK', 'a public file');
  // A request with very many different keys is answered at once (it used to take ten seconds)
  const keys = Array.from({ length: 80000 }, (_, i) => `k${i}`), since = Date.now();
  await rpc(s, 'openOne', [Object.fromEntries(keys.map(k => [k, 1]))]);
  await ask(s, '/', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: keys.map(k => `${k}=1`).join('&') });
  check(Date.now() - since < 3000, 'many keys in a request cost no time', `${Date.now() - since} ms`);
  for (const u of ['/.env', '/../.env', '/%2e%2e/.env', '/..%2f.env', '/.hidden', '/link.txt', '/%2ehidden', '/ok.txt%00.html', '/lyn.json', '/data/app.sqlite', '/src/api.lyncb', '/_lyn/../.env', '/_lyn/assets/../../lyn.json', '/%252e%252e/.env'])
    { const r = await ask(s, u); check(r.status >= 400 && !/SECRET_IN_ENV|HIDDEN|SQLite/.test(r.text), `not served: ${u}`, `${r.status} ${r.text.slice(0, 60)}`); }
} finally { await s.stop(); }

// ---- what isn't understood is refused, not ignored (S5) ----
for (const [what, above, message] of [['a role nobody can have is fine, a permission nobody has is not', '*> @Permission("nobody.has.this")\n', /nobody\.has\.this/], ['an unknown guard', '*> @Middleware("admin")\n', /Middleware/]]) {
  const r = await run(['check', app('security-refused', { 'src/pages/Index.lyncb': page('Index', above) })]);
  check(r.code !== 0 && message.test(r.out), `S5: ${what}`, r.out);
}
done('Security');
