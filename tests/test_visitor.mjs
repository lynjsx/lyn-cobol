// What only the developer at this computer may use in development: Studio, reloading, the Admin Console without signing
// in and its quick sign-in. Raw requests to `lyncb serve`, as a tunnel (ngrok, cloudflared) or a proxy on this computer
// passes them on for a visitor anywhere, and from this computer's address in the network.   node tests/test_visitor.mjs
import net from 'node:net';
import os from 'node:os';
import { app, check, done, program, same, serve } from './lib.mjs';

const PORT = Number(process.env.LYN_TEST_PORT || 4990);
const PASSWORD = 'a-password-from-the-settings', KEY = 'k'.repeat(48);
const none = '       01 WS-N               PIC 9(6)    VALUE 0.';
const answer = text => `           CALL "LYN-RPC-RETURN-TEXT" USING "${text}"\n           GOBACK.`;
const files = {
  'ui/pages/Index.lyncb': program('Index', none, '           RETURN ( <button onClick={CALL "forAdmin"}>x</button> ).'),
  'ui/api.lyncb': `${program('forAdmin', none, answer('ran forAdmin'), '*> @Auth("admin")\n')}\n${program('people', none, answer('ran people'), '*> @Admin(title="People", type="table", group="Staff")\n')}`,
};
// Without accounts the console is open to the developer at this computer; with a users table it asks who it is, and
// lists the administrators for one click
const dir = app('visitor', files, { database: 'database/app.sqlite' });
const team = app('visitor-team', { ...files, 'ui/Start.lyncb': program('START-UP', none, `           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS users (id INTEGER PRIMARY KEY, name TEXT, role TEXT);"
           CALL "LYN-DB-EXEC-SCRIPT" USING "INSERT OR IGNORE INTO users VALUES (1,'Ann','admin'),(2,'Sam','staff');"
           GOBACK.`, '*> @Init\n') }, { database: 'database/app.sqlite', auth: { table: 'users' } });
const lan = Object.values(os.networkInterfaces()).flat().find(a => a?.family === 'IPv4' && !a.internal)?.address;

/** One request as it is written here: headers may come twice. to: the address it is sent to, and so comes from; named: with a Host */
const raw = (s, line, headers, { body = '', to = '127.0.0.1', http = '1.1', named = true } = {}) => new Promise((ready, fail) => {
  const c = net.connect(s.port, to);
  let got = '';
  c.setTimeout(20000, () => c.destroy(new Error(`no answer to ${line}`)));
  c.on('connect', () => c.write(Buffer.from(`${line} HTTP/${http}\r\n${!named || headers.some(h => /^host:/i.test(h)) ? '' : `Host: localhost:${s.port}\r\n`}${headers.map(h => `${h}\r\n`).join('')}` +
    `${body ? `Content-Type: application/json\r\nContent-Length: ${body.length}\r\n` : ''}\r\n${body}`, 'latin1')));
  const end = () => { c.destroy(); ready({ status: Number(got.split(' ')[1]) || 0, text: got, cookie: got.match(/^set-cookie: ([^;]+)/im)?.[1] || '' }); };
  c.on('data', d => { got += d.toString('latin1'); if (/^content-type: text\/event-stream/im.test(got)) end(); }); // it wouldn't end
  c.on('end', end);
  c.on('error', fail);
});
const X = 'X-Lyn-Admin: 1', XS = 'X-Lyn-Studio: 1';
// Every address that is answered without signing in only in development
const OPEN = ['/_lyn/studio', '/_lyn/studio/', '/_lyn/studio/api/overview', '/_lyn/studio/api/graph', '/_lyn/studio/api/db/tables', '/_lyn/studio/api/queue', '/_lyn/studio/api/profiler', '/_lyn/hmr',
  '/_lyn/admin', '/_lyn/admin/', '/_lyn/admin/api/schema', '/_lyn/admin/api/export.csv?table=lyn_sessions2', '/_lyn/admin/api/rbac', '/_lyn/admin/api/rbac/inspect?userId=1'];
const CALL = ['POST /_lyn/admin/api/invoke', '{"id":"admin_rpc:people","args":{}}'], GRANT = ['POST /_lyn/admin/api/rbac/roles', '{"name":"r","permissions":[]}'], QUICK = ['POST /_lyn/admin/api/dev-login', '{"id":1}'];

const TUNNELS = [
  ...['X-Forwarded-For', 'X-Real-IP', 'CF-Connecting-IP', 'True-Client-IP', 'X-Client-IP', 'X-Cluster-Client-IP', 'Fly-Client-IP', 'X-Original-Forwarded-For', 'X_Forwarded_For', 'X.Real.IP'].map(h => [`${h}: 203.0.113.7`]),
  ['Forwarded: for=203.0.113.7;proto=https'], ['Forwarded: for=127.0.0.1 for=203.0.113.7'], ['Forwarded: for="127.0.0.1"203.0.113.7'], ['X-Forwarded-Host: abc.example-tunnel.dev'], ['Via: 1.1 proxy'],
  ['X-Forwarded-For: 127.0.0.1', 'X-Forwarded-For: 203.0.113.7'], ['X-Forwarded-For: 203.0.113.7', 'X_Forwarded_For: 127.0.0.1'], ['X-Forwarded-For: 127.0.0.1', 'CF-Connecting-IP: 203.0.113.7'],
  ['Forwarded: for=127.0.0.1', 'Forwarded: for=203.0.113.7'], ['X-Forwarded-For: unknown'], ['X-Forwarded-For: 127.1'],
  ['Host: abc.example-tunnel.dev', 'X-Forwarded-For: 203.0.113.7', 'X-Forwarded-Proto: https', 'Origin: https://abc.example-tunnel.dev', 'Sec-Fetch-Site: same-origin'],
  ['Host: abc.example-tunnel.dev'], ['Host: 127.evil.example'], ['Host: 127.0.0.1\xff'],
];
const HERE = [[], ['Host: 127.0.0.1'], ['Host: [::1]:8080'], ['Host: app.localhost:8080'], ['X-Forwarded-For: 127.0.0.1', 'X-Forwarded-For: ::1', 'X-Real-IP: 127.0.0.1', 'X-Forwarded-Host: localhost'], ['Forwarded: for="[::1]:4711";proto=http']];

/** Nothing for somebody elsewhere */
async function refused(s, headers, what, options = {}) {
  for (const url of OPEN) same((await raw(s, `GET ${url}`, [X, XS, ...headers], options)).status, 403, `${url}, ${what}`);
  for (const [line, body] of [CALL, GRANT, QUICK]) {
    const r = await raw(s, line, [X, ...headers], { body, ...options });
    check(r.status === 403 && !r.cookie && !r.text.includes('ran people'), `${line}, ${what}`, r.text.slice(0, 300));
  }
  const page = await raw(s, 'GET /', headers, options);
  check(page.status === 200 && !/hmr|nav\.js/.test(page.text), `the page is there, without the code for reloading: ${what}`, page.text.slice(-300));
}

const DEV = { LYN_JOBS: 'off', LYN_ENV: 'development', APP_KEY: KEY };
let quick;
// TRUSTED_PROXIES says whose X-Forwarded-For counts for @RateLimit. It makes nobody a developer
let s = await serve(dir, PORT, { args: ['--host', '0.0.0.0'], env: { ...DEV, TRUSTED_PROXIES: '*' } });
try {
  for (const h of HERE) {
    const what = `at this computer: ${h.join(', ') || 'no header'}`;
    for (const url of OPEN) check(![0, 401, 403].includes((await raw(s, `GET ${url}`, [X, XS, ...h])).status), `${url}, ${what}`);
    check((await raw(s, CALL[0], [X, ...h], { body: CALL[1] })).text.includes('ran people'), `a console function, ${what}`);
    check((await raw(s, 'GET /', h)).text.includes('/_lyn/hmr'), `pages reload by themselves, ${what}`);
  }
  for (const h of TUNNELS) await refused(s, h, h.join(', '));
  const why = await raw(s, 'GET /_lyn/studio', ['Fly-Client-IP: 203.0.113.7']);
  check(why.text.includes('Fly-Client-Ip: 203.0.113.7') && why.text.includes('open it at localhost'), 'the refusal says why', why.text);
  if (!lan) console.log('  (this computer has no address in a network: not tried from there)');
  else for (const h of [[], ['X-Forwarded-For: 127.0.0.1', 'X-Real-IP: 127.0.0.1', 'Forwarded: for=127.0.0.1']]) await refused(s, h, `from the network: ${h.join(', ') || 'no header'}`, { to: lan });

} finally { await s.stop(); }

s = await serve(team, PORT, { args: ['--host', '0.0.0.0'], env: { ...DEV, TRUSTED_PROXIES: '*' } });
try {
  for (const h of TUNNELS) {
    const r = await raw(s, QUICK[0], [X, ...h], { body: QUICK[1] }), page = await raw(s, 'GET /_lyn/admin/login', h);
    check(r.status === 403 && !r.cookie && page.status === 403 && !page.text.includes('Ann'), `no quick sign-in and no accounts for ${h.join(', ')}`, r.text.slice(0, 300));
  }
  const run = (cookie, h = [], options = {}) => raw(s, 'POST /_lyn/rpc', ['X-Lyn-Rpc: 1', `Cookie: ${cookie}`, ...h], { body: '{"fn":"forAdmin","args":[]}', ...options }).then(r => r.status);
  const signedIn = await raw(s, QUICK[0], [X], { body: QUICK[1] });
  quick = signedIn.cookie;
  same([signedIn.status, await run(quick), await run(quick, ['X-Forwarded-For: 127.0.0.1'])], [200, 200, 200], 'the quick sign-in and its session at this computer');
  same([await run(quick, ['X-Real-IP: 203.0.113.7']), await run(quick, ['Host: abc.example-tunnel.dev']), lan ? await run(quick, [], { to: lan }) : 401], [401, 401, 401], 'its session is nobody elsewhere');
  same([(await raw(s, 'GET /_lyn/admin', [`Cookie: ${quick}`, 'X-Real-IP: 203.0.113.7'])).status, await run(quick)], [403, 200], 'nor opens the console there, and it goes on here');
  // Studio makes the session somebody else's: how it was made stays, there and back
  const as = async (action, body, cookie) => { const r = await raw(s, `POST /_lyn/studio/api/impersonation/${action}`, [XS, `Cookie: ${cookie}`], { body }); return r.cookie || cookie; };
  const sam = await as('start', '{"id":2}', quick);
  same([await run(sam), await run(sam, ['X-Real-IP: 203.0.113.7'])], [403, 401], 'as another account: that one here, nobody elsewhere');
  const back = await as('stop', '{}', sam);
  same([await run(back), await run(back, ['X-Real-IP: 203.0.113.7'])], [200, 401], 'and back');
  quick = back;

  // Names that are no text, headers that are there twice, and headers that somebody tries to hide
  const studio = async (more, options) => (await raw(s, 'GET /_lyn/studio/api/overview', [XS, ...more], options)).status, login = async (more, options = {}) => (await raw(s, QUICK[0], [X, ...more], { body: QUICK[1], ...options })).status;
  for (const j of ['\xff\xfe', 'localhost\0', 'localhost\xc3', '\xed\xa0\x80', 'local\0host', 'localhost\x7f', '\0', '\xe2\x98', '\xe2\x80\xaelocalhost', '<script>', 'a b', 'a'.repeat(9000), `${'a'.repeat(245)}.localhost.evil.test`]) {
    const got = [await studio([`Host: ${j}`]), await login([`Host: ${j}`]), await studio([`Origin: http://${j}`]), await login([`Origin: http://${j}`]), await studio([`Sec-Fetch-Site: same-origin${j}`]), await studio([`X-Forwarded-For: ${j}`]), await login([`X-Forwarded-Host: ${j}`])];
    check(got.every(c => c === 400 || c === 403), `Host, Origin, Sec-Fetch-Site and what a proxy adds with ${JSON.stringify(j).slice(0, 40)} are refused`, got);
  }
  for (const [what, status, ...twice] of [['Host', 400, 'Host: localhost', 'Host: evil.test'], ['Host, the same', 400, 'Host: localhost', 'Host: localhost'], ['Origin', 400, 'Origin: http://localhost', 'Origin: http://evil.test'], ['Sec-Fetch-Site', 403, 'Sec-Fetch-Site: same-origin', 'Sec-Fetch-Site: cross-site'],
    ['Sec-Fetch-Site, one of them empty', 403, 'Sec-Fetch-Site: cross-site', 'Sec-Fetch-Site:'], ['X-Forwarded-For', 403, 'X-Forwarded-For: 127.0.0.1', 'x-forwarded-for: 9.9.9.9'], ['Forwarded', 403, 'Forwarded: for=127.0.0.1', 'Forwarded: for=9.9.9.9']])
    same([await studio(twice), await login(twice), await studio([...twice].reverse()), await login([...twice].reverse())], [status, status, status, status], `twice, in either order: ${what}`);
  const few = Array.from({ length: 90 }, (_, i) => `A${i}: 1`);
  same([await studio(few), await login(few), await studio([...few, 'X-Forwarded-For: 9.9.9.9']), await login([...few, 'X-Forwarded-For: 9.9.9.9'])], [200, 200, 403, 403], 'one header of a proxy behind 90 others is enough');
  for (const [what, ...more] of [['300 others', ...few, ...few.map(h => `B${h}`), ...few.map(h => `C${h}`), 'X-Forwarded-For: 9.9.9.9'], ['a blank after its name', 'X-Real-IP : 9.9.9.9'], ['a NUL in its name', 'X-Real\0-IP: 9.9.9.9'], ['a folded line', 'A: 1', ' X-Real-IP: 9.9.9.9'], ['a bare line feed', 'A: 1\nX-Real-IP: 9.9.9.9'], ['a bare carriage return', 'A: 1\rX-Real-IP: 9.9.9.9']]) {
    const got = [await studio(more), await login(more)];
    check(got.every(c => c === 400 || c === 403), `a proxy's header can't be hidden by ${what}`, got);
  }
  const old = { http: '1.0', named: false }, relayed = 'X-Real-IP: 203.0.113.7'; // (no Host: the address it comes from decides)
  same([await login([], old), await login(['Host: \t '], old), await studio([], old), await login([relayed], old), await login(['Host:', relayed], old), await studio([relayed], old)], [200, 200, 200, 403, 403, 403], 'a request that names no host');
} finally { await s.stop(); }

s = await serve(team, PORT, { env: { ...DEV, LYN_ADMIN_PASSWORD: PASSWORD } });
const tunnel = TUNNELS.find(h => h.length > 4), NAME = tunnel.find(h => /^Host:/i.test(h)).slice(5).trim();
try {
  const again = await raw(s, QUICK[0], [X], { body: QUICK[1] });
  same([again.status, again.cookie], [403, ''], 'no quick sign-in while a password is set');
  same((await raw(s, 'POST /_lyn/rpc', ['X-Lyn-Rpc: 1', `Cookie: ${quick}`], { body: '{"fn":"forAdmin","args":[]}' })).status, 401, 'and its older sessions are over');
  const shut = await raw(s, 'GET /_lyn/admin', tunnel);
  check(shut.status === 403 && shut.text.includes(`LYN_ADMIN_HOSTS=${NAME}`), 'in development a password alone does not open the console to another host name', shut.text.slice(0, 300));
} finally { await s.stop(); }

s = await serve(team, PORT, { env: { ...DEV, LYN_ADMIN_PASSWORD: PASSWORD, LYN_ADMIN_HOSTS: NAME } });
try {
  const page = await raw(s, 'GET /_lyn/admin', tunnel);
  check(page.status === 200 && page.text.includes('id="admin-login-form"') && !page.text.includes('People'), 'through a tunnel the console asks for the password', page.text.slice(0, 300));
  const inside = await raw(s, 'POST /_lyn/admin/api/login', [X, ...tunnel], { body: JSON.stringify({ username: 'admin', password: PASSWORD }) });
  same([inside.status, (await raw(s, 'GET /_lyn/admin/api/schema', [X, `Cookie: ${inside.cookie}`, ...tunnel])).status, (await raw(s, 'GET /_lyn/studio', [`Cookie: ${inside.cookie}`, ...tunnel])).status], [200, 200, 403], 'which opens it there, but not Studio');
} finally { await s.stop(); }
done('Visitors at this computer');
