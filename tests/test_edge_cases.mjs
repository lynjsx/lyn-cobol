// What Lyn Studio, the Admin Console and lyn.json do with what nobody expects: bodies of the wrong kind, tables with odd names, an
// app without anything, GitHub answering junk, demos that misbehave.   node tests/test_edge_cases.mjs
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import { networkInterfaces } from 'node:os';
import path from 'node:path';
import vm from 'node:vm';
import { LYNCB, ROOT, app, ask, check, done, hub, program, rpc, run, same, serve, sleep, ports } from './lib.mjs';

const PORT = await ports(), TMP = path.join(ROOT, 'build/tmp');
const none = '       01 WS-N               PIC 9(6)    VALUE 0.', back = '\n           GOBACK.';
const INDEX = program('Index', none, '           RETURN ( <main><h1>Home</h1></main> ).');
const S = '/_lyn/studio/api/', A = '/_lyn/admin/api/';
const XS = { 'X-Lyn-Studio': '1', 'Content-Type': 'application/json' }, XA = { 'X-Lyn-Admin': '1', 'Content-Type': 'application/json' };
let s;
const get = (action, headers = {}) => ask(s, S + action, { headers });
const raw = (action, body, headers = {}) => ask(s, S + action, { method: 'POST', headers: { ...XS, ...headers }, body });
const post = (action, body = {}, headers) => raw(action, JSON.stringify(body), headers);
const admin = (action, body, headers = {}) => ask(s, A + action, { method: body === undefined ? 'GET' : 'POST', headers: { ...XA, ...headers }, body: body === undefined ? undefined : JSON.stringify(body) });
const cookie = c => ({ Cookie: c });
const sql = (dir, q) => run(['-batch', path.join(dir, 'database/app.sqlite'), '.timeout 5000', q], { bin: 'sqlite3' });
const DATABASE = { database: 'database/app.sqlite' };

// ---------------------------------------------------------------------------------------------------------------------
// An app with accounts, and tables whose names SQL needs in quotes
// ---------------------------------------------------------------------------------------------------------------------
const TABLES = `
CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT, password_hash TEXT);
CREATE TABLE "order-items" (id INTEGER PRIMARY KEY, name TEXT, "unit price" REAL);
CREATE TABLE "we""ird tab" (a TEXT);
CREATE TABLE "ünï🍵" (a TEXT);
CREATE TABLE "order" (id INTEGER PRIMARY KEY, "group" TEXT, count INTEGER);
CREATE TABLE "</script><b>" (a TEXT);
CREATE TABLE odd (big INTEGER, bytes BLOB, text TEXT, api_token TEXT, blank TEXT);
CREATE TABLE empty_one (a TEXT);
INSERT INTO users VALUES (1,'Ada','ada@example.com','admin','HASH'), (2,'Mia','mia@example.com','member',''), (3,'Zoe','zoe@example.com','member','HASH');
INSERT INTO "order-items" VALUES (1,'Mug',2.5);
INSERT INTO "we""ird tab" VALUES ('</script><script>alert(1)</script>');
INSERT INTO "order" VALUES (1,'one',5);
INSERT INTO odd VALUES (9007199254740993, x'ff00fe', CAST(x'c328' AS TEXT), 'sk-token', NULL);
INSERT INTO odd VALUES (-9007199254740991, x'00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff00ff', 'line one
line two ☕', NULL, NULL);`;
const WHO = ['ID', 'TOKEN'].map(f => `       01 WS-${f.padEnd(18)} PIC X(40)   VALUE SPACES.`).join('\n');
const files = {
  'ui/pages/Index.lyncb': INDEX,
  'ui/pages/Reset.lyncb': program('Reset', WHO, '           CALL "LYN-PARAM-GET" USING "token" WS-TOKEN\n           RETURN ( <p>for {WS-TOKEN}</p> ).', '*> @Route("/reset/{token}")\n'),
  'ui/Jobs.lyncb': [
    program('SET-UP', '       01 WS-ID              BINARY-DOUBLE VALUE 0.\n       01 WS-HASH            PIC X(256)  VALUE SPACES.\n       01 WS-ARGS            PIC X(400)  VALUE "[]".', `           CALL "LYN-DB-SCALAR-INT" USING "SELECT COUNT(*) FROM users WHERE password_hash = 'HASH'" "[]" WS-ID
           IF WS-ID > 0
               CALL "LYN-AUTH-HASH" USING "the right one" WS-HASH
               CALL "LYN-JSON-ADD" USING WS-ARGS WS-HASH
               CALL "LYN-DB-EXEC" USING "UPDATE users SET password_hash = ? WHERE password_hash = 'HASH'" WS-ARGS
               CALL "LYN-QUEUE-PUSH" USING "fail" '{"to":"Ben"}' WS-ID
               CALL "LYN-QUEUE-PUSH" USING "fail" '{"to":"Ann"}' WS-ID
           END-IF${back}`, '*> @Init\n'),
    program('FAIL-JOB', none, `           CALL "LYN-RPC-THROW" USING "No ink"${back}`, '*> @Job("fail")\n'),
    program('CODE', none, `           CALL "LYN-RES-JSON" USING '{"token":987654321,"note":"987654321 it is","secrets":[4444,"deep-9"],"year":2026}'${back}`, '*> @Endpoint(GET, "/api/code")\n'),
    program('ROWS', none, `           CALL "LYN-RPC-RETURN-TEXT" USING "x"${back}`, '*> @Admin(title="Rows", type="form")\n*> @Params(name: string)\n'),
    program('SHORT', '       01 WS-ARGS            PIC X(12)   VALUE \'["one","two"\'.\n       01 WS-ROW             PIC X(80)   VALUE SPACES.\n       01 WS-N               BINARY-DOUBLE VALUE 7.\n       01 WS-C               BINARY-DOUBLE VALUE 0.\n       01 WS-OUT             PIC X(200)  VALUE "{}".', `           CALL "LYN-DB-EXEC" USING "INSERT INTO empty_one VALUES (?)" WS-ARGS
           MOVE RETURN-CODE TO WS-C
           CALL "LYN-DB-ONE" USING "SELECT ? AS a" WS-ARGS WS-ROW
           CALL "LYN-DB-SCALAR-INT" USING "SELECT 5" WS-ARGS WS-N
           CALL "LYN-JSON-SET-INT" USING WS-OUT "changed" WS-C
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "row" WS-ROW
           CALL "LYN-JSON-SET-INT" USING WS-OUT "n" WS-N
           CALL "LYN-DB-QUERY" USING "SELECT 1" WS-ARGS WS-ROW
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "rows" WS-ROW
           CALL "LYN-CSV-FROM-QUERY" USING "SELECT 1" WS-ARGS WS-ROW
           CALL "LYN-JSON-SET-TEXT" USING WS-OUT "csv" WS-ROW
           CALL "LYN-RES-JSON" USING WS-OUT${back}`, '*> @Endpoint(GET, "/api/short")\n'),
    program('WHOLE', '       01 WS-Q               BINARY-LONG VALUE 7.\n       01 WS-P               BINARY-LONG VALUE 7.\n       01 WS-L               BINARY-DOUBLE VALUE 0.\n       01 WS-OUT             PIC X(200)  VALUE "{}".', `           CALL "LYN-QUERY-INT" USING "q" WS-Q
           CALL "LYN-PARAM-INT" USING "p" WS-P
           MOVE WS-Q TO WS-L
           CALL "LYN-JSON-SET-INT" USING WS-OUT "q" WS-L
           MOVE WS-P TO WS-L
           CALL "LYN-JSON-SET-INT" USING WS-OUT "p" WS-L
           CALL "LYN-RES-JSON" USING WS-OUT${back}`, '*> @Endpoint(GET, "/api/whole/{p}")\n'),
    program('FILL', none, `           CALL "LYN-DB-EXEC" USING "BEGIN" "[]"
           CALL "LYN-DB-EXEC" USING "INSERT INTO odd VALUES (1, ?, 'x', ?, NULL)" '["fill-bytes-1","fill-token-2"]'
           CALL "LYN-DB-EXEC" USING "INSERT INTO odd (text) VALUES (?)" '["fill-shown-3"]'
           CALL "LYN-DB-EXEC" USING "INSERT INTO odd (text, api_token) VALUES (?2, ?1)" '["fill-token-5","fill-text-6"]'
           CALL "LYN-DB-EXEC" USING "UPDATE odd SET text = ? || api_token WHERE CASE api_token WHEN ? THEN 1 END" '["fill-token-7","fill-token-8"]'
           CALL "LYN-DB-EXEC" USING "UPDATE odd SET text = text WHERE (1, 2, 3, ?, 5) IN (SELECT * FROM odd)" '["fill-token-9"]'
           CALL "LYN-DB-EXEC" USING "ROLLBACK" "[]"
           CALL "LYN-RES-JSON" USING "{}"${back}`, '*> @Endpoint(GET, "/api/fill")\n'),
  ].join('\n'),
  '.env': 'APP_KEY=' + 'k'.repeat(40) + '\r\nCRLF_VALUE=windows\r\nAPI_TOKEN="a \'quoted\' </script> \u2615 value"\r\nEMPTY=\r\n',
};
const github = hub('edge'), OFFLINE = { ...github.env, LYN_JOBS: 'off' }; // no test asks GitHub
const dir = app('edge', files, { ...DATABASE, auth: { table: 'users' } });
fs.mkdirSync(path.join(dir, 'database'), { recursive: true });
fs.writeFileSync(path.join(dir, 'tables.sql'), TABLES);
await run(['-batch', path.join(dir, 'database/app.sqlite'), `.read ${path.join(dir, 'tables.sql')}`], { bin: 'sqlite3' });
fs.writeFileSync(path.join(dir, 'lyn.json'), fs.readFileSync(path.join(dir, 'lyn.json'), 'utf8').replaceAll(',', ',\r\n'));
s = await serve(dir, PORT, { env: { ...OFFLINE, ONLY_IN_THE_SHELL: 'yes' } });
try {
  const signed = (await admin('login', { email: 'ada@example.com', password: 'the right one' })).cookie;
  same((await admin('schema', undefined, cookie(signed))).status, 200, 'signed in to the console');
  /* ---------------- bodies ---------------- */
  for (const [what, b] of [['a list', '[1]'], ['text', '"x"'], ['a number', '5'], ['null', 'null'], ['half of it', '{"key": '], ['no JSON', 'key=API_TOKEN'], ['NUL characters', '\0\0'], ['a second value', '{} {}'], ['100 levels', '['.repeat(100) + ']'.repeat(100)]])
    for (const a of ['env/reveal', 'queue/work', 'cache/flush', 'ui/crud']) same([(await raw(a, b)).status, (await raw(a, b)).json], [400, { error: 'Send a JSON object' }], `${a} with ${what}`);
  same([(await raw('env/reveal', 'key=API_TOKEN', { 'Content-Type': 'application/x-www-form-urlencoded' })).status, (await raw('env/reveal', '{"key":"API_TOKEN"}', { 'Content-Type': 'text/plain' })).status], [400, 200], 'JSON it is, whatever its type says');
  same([(await raw('queue/work', '')).status, (await raw('cache/flush', '  ')).status], [200, 200], 'without a body it is {}');
  same((await ask(s, A + 'invoke', { method: 'POST', headers: { ...XA, ...cookie(signed) }, body: '[]' })).json, { ok: false, error: 'Send a JSON object' }, 'the console too');
  for (const [a, b, field] of [['env/reveal', { key: ['API_TOKEN'] }, 'key'], ['db/query', { sql: 'DELETE FROM empty_one', allowWrite: 'yes' }, 'allowWrite'], ['db/query', { sql: 'DELETE FROM empty_one', allowWrite: 2 }, 'allowWrite'],
    ['db/query', { sql: 'DELETE FROM empty_one', allowWrite: [1] }, 'allowWrite'], ['db/query', { sql: { a: 1 } }, 'sql'], ['db/query', { sql: 'SELECT 1\0; DELETE FROM users' }, 'sql'], ['queue/work', { maxJobs: 'all' }, 'maxJobs'], ['queue/work', { maxJobs: 0 }, 'maxJobs'], ['queue/work', { maxJobs: 1.5 }, 'maxJobs'],
    ['queue/retry', { id: 1.5 }, 'id'], ['queue/retry', { id: 'one' }, 'id'], ['queue/retry', { id: -1 }, 'id'], ['queue/retry', { id: '7.0' }, 'id'], ['queue/forget', { id: '1x' }, 'id'], ['queue/forget', { all: 'yes' }, 'all'], ['queue/forget', { id: '99999999999999999999' }, 'id'], ['cache/forget', { key: 7.5 }, 'key'],
    ['impersonation/start', { id: { $gt: 0 } }, 'id'], ['impersonation/start', { id: true }, 'id'], ['ui/add', { name: 'Card', force: 'maybe' }, 'force'], ['ui/add', { name: [] }, 'name'], ['ui/crud', { model: {} }, 'model'], ['ui/crud', { model: 'X', auth: 'on' }, 'auth'], ['ui/export', { file: 'ui/pages/Index.lyncb', author: {} }, 'author'],
    ['ui/install', { bundle: { schema: 'lyn-ui/v1' } }, 'bundle'], ['ui/remote/install', { file: 'a.lyncb', commit: 7.5 }, 'commit'], ['ui/remote/install', { file: 'a.lyncb', commit: 'main' }, 'commit'], ['ui/remote/install', { file: 'a.lyncb', repo: ['x/y'] }, 'repo']]) {
    const r = await post(a, b);
    check(r.status === 422 && r.json?.error?.includes(`"${field}"`), `${a}: ${JSON.stringify(b)} names ${field}`, `${r.status} ${r.text}`);
  }
  same((await sql(dir, 'SELECT count(*) FROM users')).out.trim(), '3', 'and nothing of it ran');
  for (const [text, status] of [['\\ud800', 400], ['\\udc00 x', 400], ['\\ud800\\u0041', 400], ['\\ud83c\\udf75', 200]]) same((await raw('db/query', `{"sql":"SELECT 1 AS n -- ${text}"}`)).status, status, `JSON with ${text}: half a character is a mistake, a whole one isn't`);
  for (const [allowWrite, status] of [[true, 200], [false, 403], [null, 403], [1, 200], ['1', 422], ['true', 422], ['yes', 422], [2, 422], [[1], 422], [[true], 422], [{}, 422], ['', 422]]) same((await post('db/query', { sql: 'DELETE FROM empty_one', allowWrite })).status, status, `allowWrite: ${JSON.stringify(allowWrite)}`);
  const huge = await raw('db/query', JSON.stringify({ sql: 'SELECT 1', filler: 'x'.repeat(40 * 1024 * 1024) })).catch(e => ({ status: 413, why: e.code }));
  same([huge.status, (await get('overview')).status], [413, 200], 'a body that is too large, and the server goes on');

  /* ---------------- .env ---------------- */
  same([(await post('env/reveal', { key: 'API_TOKEN' })).json, (await post('env/reveal', { key: 'CRLF_VALUE' })).json?.value], [{ key: 'API_TOKEN', value: 'a \'quoted\' </script> \u2615 value' }, 'windows'], 'a value with anything in it, from a file with CRLF');
  for (const key of ['ONLY_IN_THE_SHELL', 'PATH', 'HOME', '__proto__', 'nope', 'API_TOKEN=']) same((await post('env/reveal', { key })).status, 404, `env/reveal: ${key} isn't in .env`);

  /* ---------------- tables of any name, values of any kind ---------------- */
  const tables = (await get('db/tables')).json.tables, by = Object.fromEntries(tables.map(t => [t.name, t]));
  for (const [t, rows, columns] of [['order-items', 1, ['id', 'name', 'unit price']], ['we"ird tab', 1, ['a']], ['\u00fcn\u00ef\u{1f375}', 0, ['a']], ['order', 1, ['id', 'group', 'count']], ['</script><b>', 0, ['a']]]) {
    same([by[t]?.rows, by[t]?.columns.map(c => c.name)], [rows, columns], `db/tables: ${t}`);
    const r = await get(`db/rows?table=${encodeURIComponent(t)}`);
    same([r.status, r.json.total, r.json.items.length, r.json.columns?.map(c => c.name)], [200, rows, rows, columns], `db/rows: ${t}`);
  }
  for (const t of ['order-items"; DROP TABLE users; --', 'order-item', 'sqlite_master', 'main.users', 'users ', '\0']) same((await get(`db/rows?table=${encodeURIComponent(t)}`)).status, 404, `db/rows: no table ${JSON.stringify(t)}`);
  const odd = (await get('db/rows?table=odd')).json;
  same([odd.items[0].big, odd.items[0].blank, odd.items[1].big, odd.items[1].text, odd.items[1].api_token], ['9007199254740993', null, -9007199254740991, 'line one\nline two \u2615', null], 'a number JavaScript would round is text; NULL; a line break');
  check(/^binary, 3 bytes/.test(odd.items[0].bytes) && /^binary, 2 bytes/.test(odd.items[0].text) && !JSON.stringify(odd.items).includes('sk-token'), 'bytes, text that is no UTF-8, a token', JSON.stringify(odd.items));
  same((await post('db/query', { sql: 'SELECT * FROM odd' })).json.rows, odd.items, 'the SQL Runner shows the same');
  for (const [q, want] of [['page=0', 1], ['page=-3', 1], ['page=x', 1], ['page=9223372036854775807&perPage=100', 'large'], ['page=99999999999999999999', 'any'], ['perPage=0', 1]]) {
    const r = await get(`db/rows?table=users&${q}`);
    check(r.status === 200 && (want === 'any' || (want === 'large' ? r.json.items.length === 0 : r.json.page === want && r.json.items.length === 3)), `db/rows: ${q}`, r.text);
  }
  for (const [q, status] of [['SELECT 1; -- a comment', 200], ['SELECT 1 /* a */ ; /* b */ -- c', 200], ['/* a */ SELECT 1', 200], ['SELECT 1; /* a */ DELETE FROM users', 403], ['SELECT 1; -- a\nDELETE FROM users', 403], [';;', 403], ['\t\n DELETE FROM users', 403], ['WITH d AS (SELECT 1) INSERT INTO users (name) SELECT 1', 403],
    ["SELECT load_extension('x')", 500], ["SELECT writefile('x', 'y')", 500], ['PRAGMA query_only = OFF', 403], ["ATTACH DATABASE '/tmp/x' AS y", 403], ['DETACH main', 403], ['REINDEX', 403], ['ANALYZE', 403], ['SAVEPOINT a', 403], ['EXPLAIN DELETE FROM users', 403], ['EXPLAIN QUERY PLAN SELECT * FROM users', 200]])
    same((await post('db/query', { sql: q })).status, status, `SQL Runner: ${q}`);
  for (const q of ['SELECT 1; DELETE FROM users', 'WITH x AS (SELECT 1) DELETE FROM users', 'PRAGMA user_version = 5', 'PRAGMA user_version(5)', '/*xxx table_info(*/PRAGMA writable_schema=1', 'PRAGMA journal_mode(DELETE)', 'PRAGMA table_info = 5', 'PRAGMA', "ATTACH 'x.db' AS x", 'BEGIN', 'VACUUM', '-- SELECT\nDROP TABLE users', "INSERT INTO users (name) VALUES ('x') RETURNING id"]) {
    const r = await post('db/query', { sql: q });
    check(r.status === 403 && /^Not run, because .*\. To run it anyway, enable "Allow write queries"$/s.test(r.json?.error), `not run: ${q}`, `${r.status} ${r.text}`);
  }
  for (const q of ['EXPLAIN SELECT * FROM users', 'PRAGMA table_info(users)', 'PRAGMA main.table_info(users)', 'PRAGMA user_version;', 'VALUES (1), (2)', ' select 1 ; ', "SELECT * FROM pragma_table_info('users')"]) same((await post('db/query', { sql: q })).status, 200, `a read: ${q}`);
  const upTo = more => ({ sql: `WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n${more}) SELECT i FROM n` });
  const many = (await post('db/query', upTo(' WHERE i < 500'))).json, endless = await post('db/query', upTo(''));
  same([many.rows.length, many.count, endless.status, endless.json.error], [200, 500, 500, 'Stopped: it took more than 10 seconds'], 'the first 200 rows and how many there are; a query without an end is stopped');
  same((await sql(dir, 'SELECT count(*) FROM users')).out.trim(), '3', 'nothing was written');
  const wrote = (await post('db/query', { sql: "UPDATE \"order\" SET count = 1; UPDATE \"order-items\" SET \"unit price\" = 2.5; UPDATE odd SET blank = 'x' WHERE big > 0; UPDATE odd SET blank = NULL", allowWrite: true })).json;
  same([wrote.type, wrote.affected, typeof wrote.durationMs], ['statement', 5, 'number'], 'with "Allow write queries" several run, and all they changed counts');
  same([(await post('db/query', { sql: 'SELECT * FROM nowhere' })).status, (await post('db/query', { sql: 'DELETE FROM empty_one', allowWrite: true })).status, (await rpc(s, 'nothing')).status !== 500], [500, 200, true], 'after a failed read the connection still writes');

  /* ---------------- values that their field cut ---------------- */
  same([(await ask(s, '/api/short')).json, (await sql(dir, 'SELECT COUNT(*) FROM empty_one')).out.trim()], [{ changed: -1, row: '', n: 0, rows: '[]', csv: '' }, '0'], 'a list of values that isn\'t whole: the statement doesn\'t run, and doesn\'t write NULL');
  check(s.log.includes('The values of "INSERT INTO empty_one VALUES (?)" aren\'t whole JSON, so it didn\'t run'), 'and the log says why', s.log.slice(-600));

  for (const [n, want] of [['2147483647', 2147483647], ['-2147483648', -2147483648], ['2147483648', 0], ['4294967297', 0], ['-4294967295', 0], ['99999999999999999999', 0]])
    same((await ask(s, `/api/whole/${n}?q=${n}`)).json, { q: want, p: want }, `${n} in an address: a number that a BINARY-LONG can't hold isn't another row's`);

  /* ---------------- jobs ---------------- */
  await post('db/query', { sql: 'UPDATE lyn_jobs SET max_attempts = 1, available_at = 0; UPDATE lyn_jobs SET id = 9007199254740993 WHERE id = 2', allowWrite: true });
  await sql(dir, 'UPDATE lyn_jobs SET max_attempts = 1, available_at = 0');
  await sql(dir, 'UPDATE lyn_jobs SET id = 9007199254740993 WHERE id = 2');
  same((await post('queue/work')).json?.stats?.failed, 2, 'two jobs fail');
  const failed = (await get('queue')).json.failed;
  same(failed.map(f => f.id).sort(), ['9007199254740993', 1].sort(), 'an id JavaScript would round is text');
  same([(await post('queue/retry', { id: 9007199254740992 })).status, (await post('queue/retry', { id: 77 })).status, (await post('queue/forget', { id: 77 })).status], [404, 404, 404], 'one that isn\'t there');
  same([(await post('queue/retry', { id: '9007199254740993' })).status, (await post('queue/retry', { id: '9007199254740993' })).status], [200, 404], 'the exact one, once');
  const twice = await Promise.all([post('queue/forget', { id: 1 }), post('queue/forget', { id: 1 })]);
  same(twice.map(r => r.status).sort(), [200, 404], 'the same again at the same time');

  /* ---------------- impersonation, Access Control ---------------- */
  const before = (await post('impersonation/start', { id: 2 })).cookie;
  same([(await post('impersonation/start', { id: 99 }, cookie(before))).status, (await get('impersonation', cookie(before))).json.currentUser?.name], [404, 'Mia'], 'an unknown account changes nothing about who is signed in');
  const inspect = async id => { const r = await admin(`rbac/inspect?userId=${encodeURIComponent(id)}`, undefined, cookie(signed)); return [r.status, r.json?.ok]; };
  same([await inspect(1), await inspect(999), await inspect('x\' OR 1=1 --')], [[200, true], [404, false], [404, false]], 'rbac/inspect: only an account that is there');
  for (const [a, b, field] of [['rbac/roles', { name: ['x'] }, 'name'], ['rbac/roles', { name: 'A', permissions: 'teas.view' }, 'permissions'], ['rbac/roles', { name: 'A', permissions: [{}] }, 'permissions'], ['rbac/roles', { id: 'x', name: 'A' }, 'id'], ['rbac/roles', { id: 1.5, name: 'A' }, 'id'], ['rbac/groups', { name: 'A', roleIds: '1' }, 'roleIds'],
    ['rbac/groups', { name: 'A', memberIds: {} }, 'memberIds'], ['rbac/permissions', { key: { a: 1 } }, 'key'], ['login', { email: ['ada@example.com'], password: 'x' }, 'email'], ['dev-login', { id: [1] }, 'id'], ['invoke', { id: ['x'] }, 'id'], ['invoke', { id: 'admin_rpc:ROWS', args: 'x' }, 'args']]) {
    const r = await admin(a, b, a === 'login' || a === 'dev-login' ? {} : cookie(signed));
    check(r.status === 422 && r.json?.ok === false && r.json.error.includes(`"${field}"`), `${a}: ${JSON.stringify(b)} names ${field}`, `${r.status} ${r.text}`);
  }
  await sql(dir, 'DELETE FROM users WHERE id = 1');
  same((await admin('schema', undefined, cookie(signed))).status, 401, 'a deleted account is out at once');
  const NAME = 'Ann "The \\ Boss"\\\n</script><script>alert(1)</script>\u2028\'&amp;';
  await sql(dir, "INSERT INTO users VALUES (1, CAST(x'41c3' AS TEXT), 'ada@example.com', 'admin', '')");
  same(JSON.parse((await ask(s, '/_lyn/admin/login')).text.match(/const LOGIN = (.*);/)?.[1]).devAccounts[0].name, 'A\ufffd', 'a name that is no UTF-8 doesn\'t empty the page\'s data');
  await sql(dir, `UPDATE users SET name = CAST(x'${Buffer.from(NAME).toString('hex')}' AS TEXT) WHERE id = 1`);
  const login = (await ask(s, '/_lyn/admin/login')).text, data = login.match(/const LOGIN = ([^\n]*);/)?.[1] ?? '';
  same([JSON.parse(data).devAccounts[0].name, vm.runInNewContext(`(${data})`).devAccounts[0].name, /[<>&']/.test(data), login.includes('alert(1)</script>')], [NAME, NAME, false, false], 'and one with quotes, backslashes, a line break and a tag stays data');

  /* ---------------- the profiler keeps no secret ---------------- */
  await post('profiler/clear');
  const SECRET = 'hush-hush-7';
  await ask(s, `/?token=${SECRET}&q=tea`, { headers: { 'X-Api-Key': SECRET, 'X_Auth_Token': SECRET, 'Proxy-Authorization': `Basic ${SECRET}`, Referer: `http://localhost/login?password=${SECRET}`, Cookie: `a=${SECRET}` } });
  for (const [body, type] of [[`{"fn":"unknown.fn","args":["${SECRET}"]}`, 'application/json'], [`{"fn":"a","args":["${SECRET}"`, 'application/json'], [`password=${SECRET}`, 'text/plain'], [`<password>${SECRET}</password>`, 'application/xml']])
    await ask(s, '/_lyn/rpc', { method: 'POST', body, headers: { 'Content-Type': type, 'X-Lyn-Rpc': '1' } });
  const seen = await get('profiler');
  same([seen.json.entries.length > 1, seen.text.includes(SECRET), seen.json.entries.some(e => e.uri.includes('q=tea'))], [true, false, true], 'in addresses, headers, arguments and bodies, whole or not');
  // an address in an address, encoded or not: in the address, a form, JSON, and where somebody comes from
  await post('profiler/clear');
  for (const to of [`/reset?token=${SECRET}`, encodeURIComponent(`/reset?token=${SECRET}`), encodeURIComponent(encodeURIComponent(`/reset?a=1&token=${SECRET}`))]) {
    await ask(s, `/?next=${to}&q=tea`, { headers: { Referer: `http://localhost/login?next=${to}` } });
    await ask(s, '/_lyn/rpc', { method: 'POST', body: `back=${to}&q=tea`, headers: { 'Content-Type': 'application/x-www-form-urlencoded' } });
    await ask(s, '/_lyn/rpc', { method: 'POST', body: JSON.stringify({ back: decodeURIComponent(to), note: `it was ${SECRET}` }), headers: { 'Content-Type': 'application/json' } });
  }
  const nested = await get('profiler'), first = nested.json.entries.filter(e => e.uri.includes('next='));
  same([nested.json.entries.length, nested.text.includes(SECRET), first.map(e => /^\/\?next=[^&]*•+&q=tea$/.test(e.uri)), first.every(e => /•/.test(e.params.query.next))], [9, false, [true, true, true], true], 'nor in an address that stands in another one');
  await post('profiler/clear');
  for (const u of ['/reset/link-link-1', '/reset/li%6Ek%2Dlink-2?x=1']) same((await ask(s, u)).status, 200, `${u} is a page`);
  await ask(s, '/?back=1', { headers: { Referer: 'http://localhost/reset/link-link-5?x=2' } });
  same((await ask(s, '/reset/link-link-1', { method: 'POST' })).status, 405, 'a page takes no POST');
  const paths = await get('profiler');
  check(!/li(nk|%6Ek)(-|%2d)link-[125]/i.test(paths.text) && paths.json.entries.some(e => e.uri === '/reset/[REDACTED]?x=1' || e.uri.startsWith('/reset/••')), 'nor in a path whose route calls it a token', JSON.stringify(paths.json.entries.map(e => e.uri)));
  await post('profiler/clear');
  await ask(s, '/api/fill');
  const fill = JSON.stringify((await get('profiler')).json.entries[0].queries.map(q => [q.sql, q.bindings]));
  check(/fill-shown-3/.test(fill) && fill.includes('SELECT * FROM odd') && !/fill-(token|bytes)-/.test(fill), 'a value for a column with a secret, however the statement says it', fill);
  await post('profiler/clear');
  const code = (await ask(s, '/api/code')).text, kept = (await get('profiler')).text;
  for (const t of ['987654321', '4444', 'deep-9']) same([code.includes(t), kept.includes(t)], [true, false], `an answer with ${t}: the browser gets it, the profiler doesn't keep it`);
  check(kept.includes('2026'), '2026 is no secret', kept.slice(0, 1500));
} finally { await s.stop(); }

// ---------------------------------------------------------------------------------------------------------------------
// Demos from a repository, and GitHub on a bad day (what a demo may not do is in run_devtools.c)
// ---------------------------------------------------------------------------------------------------------------------
const site = app('edge-hub', { 'ui/pages/Index.lyncb': INDEX }, DATABASE);
fs.appendFileSync(path.join(site, '.env'), '\nTOKEN="demo-hush"\n');
const SHA = 'c'.repeat(40);
const RAW = f => `https://raw.githubusercontent.com/a/b/${SHA}/${f}`, TIP = 'https://api.github.com/repos/a/b/commits/main';
const page = (fields, body) => program('Demo', fields, `${body}\n           RETURN ( <p>drawn</p> ).`);
const TAG = program('Tag', '       01 WS-LABEL           PIC X(20)   VALUE SPACES.\n       01 WS-N               PIC 9(4)    VALUE 0 IS STATE.', '           CALL "LYN-PROP-GET" USING "label" WS-LABEL\n           RETURN ( <button onClick={ADD 1 TO WS-N}>{WS-LABEL}{WS-N}</button> ).');
const world = {
  [TIP]: [200, JSON.stringify({ sha: SHA })],
  [RAW('Tag.lyncb')]: [200, TAG],
  [RAW('Demo.lyncb')]: [200, program('Demo', none, '           RETURN ( <div><Tag label="x" /></div> ).', '*> @Use("Whatever.Components")\n')],
  [RAW('Endless.lyncb')]: [200, page('       01 WS-G               PIC 9       VALUE 1.', '           PERFORM UNTIL WS-G = 0\n               CONTINUE\n           END-PERFORM')],
  // Over the memory limit at once, and then there until it is stopped
  [RAW('Hungry.lyncb')]: [200, page(Array.from({ length: 12 }, (_, i) => `       01 WS-PART-${i}          PIC X(60000000).`).join('\n'), `${Array.from({ length: 12 }, (_, i) => `           MOVE ALL "xy" TO WS-PART-${i}`).join('\n')}\n           CONTINUE AFTER 60 SECONDS`)],
  // A directive of cobc puts a line #include into the C it makes
  [RAW('Includes.lyncb')]: [200, `>>IMP INCLUDE "${site}/.env"\n${page(none, '           CONTINUE')}`],
  [RAW('Socket.lyncb')]: [200, page('       01 WS-R               BINARY-LONG VALUE 0.', '           CALL "socket" USING BY VALUE 2 BY VALUE 1 BY VALUE 0 RETURNING WS-R\n           IF WS-R >= 0\n               DISPLAY "connected"\n           END-IF')],
  [RAW('Throws.lyncb')]: [200, page(none, '           CALL "LYN-RPC-THROW" USING "no X"')],
};
const tell = more => github.tell({ ...world, ...more });
tell({});
s = await serve(site, PORT, { env: { ...OFFLINE, AWS_SECRET: 'aws-hush' } });
try {
  const frame = { 'Sec-Fetch-Site': 'same-origin' }, demo = f => ask(s, `${S}ui/remote/demo?repo=a/b&file=Tag.lyncb&demo=${f}.lyncb`, { headers: frame, timeout: 150000 });
  const good = await demo('Demo');
  const inline = [...good.text.matchAll(/<script(?![^>]*json)[^>]*>([^]*?)<\/script>/g)].map(m => m[1]);
  check(good.status === 200 && !/<script[^>]* src=/.test(good.text) && !good.text.includes('/_lyn/hmr') && inline.length >= 2, 'a demo gets no files from this server: its scripts are in the page', `${good.status} ${good.text.slice(0, 600)}`);
  for (const t of inline) { let why = ''; try { new vm.Script(t); } catch (e) { why = String(e); } same(why, '', 'each of them whole'); }
  for (const f of ['Includes', 'Socket']) {
    const r = await demo(f);
    check(r.status === 500 && !r.text.includes('demo-hush') && !r.text.includes('connected') && !r.text.includes('drawn'), `${f}: refused`, `${r.status} ${r.text.slice(0, 600)}`);
  }
  const t0 = Date.now(), slow = await demo('Endless');
  same([slow.status, slow.text.split('\n')[0]], [500, 'The demo took too long: it was stopped.'], 'one without an end is stopped');
  check(Date.now() - t0 < 60000, 'in time', `${Date.now() - t0} ms`);
  const hungry = await demo('Hungry');
  check(hungry.status === 500 && hungry.text.startsWith('The demo used more than 512 MB of memory: it was stopped.'), 'and one that fills the memory', `${hungry.status} ${hungry.text.slice(0, 800)}`);
  const thrown = await demo('Throws');
  same([thrown.status, thrown.text.includes('no X'), (await get('overview')).status], [500, true, 200], 'an error in a demo stays in the demo, and says which');
  const keptDemos = path.join(site, '.lyn-cache/studio-demos'), large = fs.readdirSync(keptDemos, { recursive: true }).filter(f => fs.statSync(path.join(keptDemos, String(f))).size > 10e6);
  same([large, fs.readdirSync(keptDemos).filter(f => fs.existsSync(path.join(keptDemos, f, 'tmp')))], [[], []], 'no large file and no temporary folder stays with a demo');
  check((await get('overview')).json.pagesCount === 1, 'and none of it is a part of the app');

  /* The app answers others while a demo runs. One runs at a time; the others wait for half a minute, and then say so. */
  const quickly = async what => { const at = Date.now(), r = [(await ask(s, '/')).status, (await get('overview')).status]; same([r, Date.now() - at < 5000], [[200, 200], true], `the app answers while ${what} (${Date.now() - at} ms)`); };
  const queue = Array.from({ length: 5 }, () => demo('Endless'));
  await sleep(3000);
  await quickly('a demo runs and four wait');

  /* GitHub: out of reach, refusing, or answering something else */
  const remote = q => get(`ui/remote?repo=a/b&refresh=1${q}`, XS), sha2 = 'd'.repeat(40), TREE = `https://api.github.com/repos/a/b/git/trees/${sha2}?recursive=1`, REG = `https://raw.githubusercontent.com/a/b/${sha2}/registry.json`;
  for (const [what, answer] of [['no network', [0, '']], ['the limit of requests', [403, '{"message":"API rate limit exceeded"}']], ['junk', [200, '<html>']], ['a commit that is none', [200, '{"sha":"../../x"}']], ['a repository that has moved', [301, '{}']]]) {
    tell({ 'https://api.github.com/repos/a/b/commits/off': answer });
    const r = await remote('&branch=off');
    same([r.status, typeof r.json?.error, (await get('overview')).status], [502, 'string', 200], `GitHub: ${what}`);
  }
  for (const [what, more, want] of [['a registry that is no JSON, and no tree', { [REG]: [200, 'junk'], [TREE]: [500, ''] }, null], ['a registry with values of the wrong kind', { [REG]: [200, JSON.stringify({ components: [5, null, 'x', { file: 7 }, { file: 'A.lyncb', name: ['x'], tags: 'x', contributor: 'me', website: 'https://x.test' }, { name: 'B', file: '/B.lyncb', tags: [1, null, { a: 1 }], contributor: { website: 'java\nscript:x' } }] })] }, ['A.lyncb', 'B.lyncb']],
    ['no list at all', { [REG]: [200, '{"components":{"a":1}}'] }, []],
    ['a tree with values of the wrong kind', { [REG]: [404, ''], [TREE]: [200, JSON.stringify({ tree: [5, null, 'x', { path: 7, type: 'blob' }, { path: 'A.lyncb', type: 'blob' }, { path: 'B.lyncb', type: 'tree' }, { path: ['C.lyncb'], type: 'blob' }, { path: 'x/../D.lyncb', type: 'blob' }] })] }, ['A.lyncb']],
    ['a tree that is no list', { [REG]: [404, ''], [TREE]: [200, '{"tree":{"path":"A.lyncb"}}'] }, []]]) {
    tell(more);
    const r = await remote(`&branch=${sha2}`);
    if (want === null) same([r.status, typeof r.json?.error], [502, 'string'], what);
    else same([r.status, r.json?.items?.map(i => i.file)], [200, want], what);
  }
  const turns = (await Promise.all(queue)).map(r => `${r.status} ${r.text.split('\n')[0]}`);
  check(turns.includes('503 Other demos are still being made: open this one again in a moment.') && turns.filter(t => t === '500 The demo took too long: it was stopped.').length >= 1, 'five demos without an end: some had their turn, the others are told', turns);
  tell({ 'https://api.github.com/repos/a/b/commits/slow': [200, JSON.stringify({ sha: sha2 }), 4000], [REG]: [200, '{"components":[]}'] });
  const late = remote('&branch=slow');
  await sleep(500);
  await quickly('GitHub takes its time');
  same((await late).status, 200, 'which gives an answer in the end');
  tell({});
  same((await post('ui/remote/install', { repo: 'a/b', file: 'Tag.lyncb', commit: SHA })).status, 200, 'then it works again');
  const part = n => ({ [RAW(`${n}.lyncb`)]: [200, program(n, none, `           RETURN ( <i>${n}</i> ).`), 1000] });
  tell({ ...part('One'), ...part('Two'), ...part('Three') });
  const three = await Promise.all(['One', 'Two', 'Three'].map(n => post('ui/remote/install', { repo: 'a/b', file: `${n}.lyncb`, commit: SHA })));
  same([three.map(r => r.status), Object.keys(JSON.parse(fs.readFileSync(path.join(site, 'lyn-ui.lock.json'))).components).length], [[200, 200, 200], 4], 'three installed at once, and each of them in the lock file');
  const lacks = await post('ui/install', { bundle: JSON.stringify({ schema: 'lyn-ui/v1', name: 'Uses', source: program('Uses', none, '           RETURN ( <div><Missing /></div> ).'), requires: ['App.Components.Missing'] }) });
  check(lacks.status === 422 && /Missing/.test(lacks.json.error), 'a component that needs another one says which', lacks.text);
  same((await ask(s, '/')).status, 200, 'nothing is written and the app goes on');
  const uses = () => post('ui/install', { bundle: JSON.stringify({ schema: 'lyn-ui/v1', name: 'Uses', source: program('Uses', none, '           RETURN ( <div><Missing /></div> ).') }) });
  const silent = await uses(), there = f => fs.existsSync(path.join(site, 'ui/components', f));
  check(silent.status === 422 && /Missing/.test(silent.json.error) && !there('Uses.lyncb') && !there('Missing.lyncb'), 'one that doesn\'t say so too, and it isn\'t written', silent.text);
  const missing = await post('ui/install', { bundle: JSON.stringify({ schema: 'lyn-ui/v1', name: 'Missing', source: program('Missing', none, '           RETURN ( <i>here</i> ).') }) });
  same([missing.status, (await uses()).status, there('Uses.lyncb')], [200, 200, true], 'with the other one in place it goes in');
  /* A file is saved while a demo runs: the demo makes room for the new app */
  tell({});
  await sleep(3000);
  const cut = demo('Endless');
  await sleep(2500);
  fs.writeFileSync(path.join(site, 'ui/pages/Index.lyncb'), INDEX.replace('Home', 'Saved'));
  const ended = await cut, at = Date.now();
  same([ended.status, ended.text], [500, 'The server stopped or started again meanwhile: open the demo again.\n'], 'a demo that is cut off says so');
  for (let i = 0; i < 300 && !(await ask(s, '/').catch(() => ({ text: '' }))).text.includes('Saved'); i++) await sleep(100);
  check((await ask(s, '/')).text.includes('Saved'), 'and the new page is there', `${Date.now() - at} ms`);
} finally { await s.stop(); }

// ---------------------------------------------------------------------------------------------------------------------
// An app without anything, folders that can't be written, a port in use
// ---------------------------------------------------------------------------------------------------------------------
const bare = path.join(TMP, 'edge bare \u00e9');
fs.rmSync(bare, { recursive: true, force: true });
fs.mkdirSync(path.join(bare, 'ui/pages'), { recursive: true });
fs.writeFileSync(path.join(bare, 'ui/pages/Index.lyncb'), INDEX.replaceAll('\n', '\r\n'));
s = await serve(bare, PORT, { env: OFFLINE });
try {
  same((await ask(s, '/')).status, 200, 'a folder with a blank and an accent, a page with CRLF, no lyn.json and no .env');
  const READS = ['overview', 'routes', 'graph', 'services', 'middlewares', 'impersonation', 'db/tables', 'migrations', 'queue', 'cache', 'profiler', 'ui/catalog', 'diagnostics', 'live', 'schedules', 'mail'];
  for (const a of READS) same((await get(a, XS)).status, 200, `${a} of an app without anything`);
  same((await get('overview')).json.env, [], 'no .env, no variables');
  for (const [a, b] of [['impersonation/start', { id: 1 }], ['impersonation/stop', {}], ['env/reveal', { key: 'X' }]]) { const r = await post(a, b); check(r.status < 500, `${a} of an app without anything`, `${r.status} ${r.text}`); }
  if (process.getuid?.() !== 0) {
    fs.mkdirSync(path.join(bare, 'ui/components'), { recursive: true });
    for (const f of ['ui/pages', 'ui/components']) fs.chmodSync(path.join(bare, f), 0o555);
    const added = await post('ui/add', { name: 'Card' });
    for (const f of ['ui/pages', 'ui/components']) fs.chmodSync(path.join(bare, f), 0o755);
    same([added.status, typeof added.json?.error], [500, 'string'], 'a folder that can\'t be written: an error that says so');
  }
  const taken = await run(['serve', bare, '--port', String(PORT)], { timeout: 20000 });
  check(taken.code !== 0 && taken.out.includes(String(PORT)), 'a port in use is named', taken.out);
} finally { await s.stop(); }
/* The console of an app with accounts, whatever it asks for, while the database can't be read: only who needs no account comes in */
for (const [name, config, env, quick] of [['ability', { admin: { ability: 'console' } }, {}, false], ['password', {}, { LYN_ADMIN_PASSWORD: 'long-enough-pw' }, false], ['none', {}, {}, true]]) {
  const dir = app(`edge-down-${name}`, { 'ui/pages/Index.lyncb': INDEX }, { ...DATABASE, ...config });
  s = await serve(dir, PORT, { env: { ...OFFLINE, ...env } });
  try {
    await run(['-batch', path.join(dir, 'database/app.sqlite'), '.timeout 5000', '.dbconfig defensive off', "CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT, role TEXT); PRAGMA writable_schema = ON; INSERT INTO sqlite_master (type, name, tbl_name, rootpage, sql) VALUES ('table', 'half', 'half', 0, 'CREATE TABLE half ('); PRAGMA schema_version = 4242;"], { bin: 'sqlite3' });
    const answers = [], SAID = /^The database can't be read, so Lyn can't tell who may come in here\. The server's terminal or log has the details\.$/, open = name === 'password';
    for (const [a, body] of [['rbac'], ['rbac/roles', { name: 'x' }], ['rbac/inspect?userId=1'], ['schema'], ['invoke', { id: 'x' }], ['login', { email: 'ann@example.com', password: 'long-enough-pw' }], ...quick ? [['dev-login', { id: 1 }]] : []]) answers.push(await admin(a, body));
    same(answers.map(r => [r.status, SAID.test(r.json?.error)]), answers.map(() => open ? [401, false] : [503, true]), `the database is down, ${name}: ${open ? 'the console asks for its own password' : '503 as JSON, without what the database said'}`);
    const page = await ask(s, '/_lyn/admin', {});
    same([page.status, page.text.includes('can&#39;t tell who may come in here'), page.text.includes('malformed')], [open ? 200 : 403, !open, false], `the database is down, ${name}: ${open ? 'the sign-in page' : 'the page that says no, with the reason'}`);
    if (open) {
      const inside = await admin('login', { email: 'admin', password: 'long-enough-pw' });
      same([inside.status, !!inside.cookie], [200, true], 'the password of the settings needs no database');
      const as = async a => ask(s, `/_lyn/admin/${a}`, { headers: { 'X-Lyn-Admin': '1', Cookie: inside.cookie } }), schema = await as('api/schema'), rbac = await as('api/rbac');
      same([schema.status, schema.json.loggedIn, schema.json.rbacSummary, rbac.status, rbac.json.error, (await as('')).status], [200, true, { permissions: 0, roles: 0, groups: 0 }, 503, "The database can't be read. The server's terminal or log has the details.", 200], 'and what needs it says so');
    }
  } finally { await s.stop(); }
}

/* lyn.json without a database: the app has one in memory, so nothing in Studio is without it */
s = await serve(app('edge-no-database', { 'ui/pages/Index.lyncb': INDEX }, { database: null }), PORT, { env: OFFLINE });
try {
  same((await get('overview')).json.dbConnected, true, 'an app without "database" has one in memory');
  same([(await get('db/tables')).status, (await get('queue')).status, (await get('migrations')).status], [200, 200, 200], 'the lists are there');
} finally { await s.stop(); }

/* The cache in Redis: a small one of our own, which also holds what other programs keep there */
const store = new Map([['session:of-another-program', 'x'], ['lyn:cachet', 'x']]), log = [];
let broken = false;
const bulk = t => t === null ? '$-1\r\n' : `$${Buffer.byteLength(t)}\r\n${t}\r\n`;
const redis = net.createServer(c => {
  let buf = '';
  if (broken) return void c.resume().end('*2\r\n$1\r\n7'); // stops in the middle of an answer
  c.on('error', () => {});
  c.on('data', d => {
    buf += d.toString('latin1');
    for (;;) {
      const m = buf.match(/^\*(\d+)\r\n/);
      if (!m) return;
      let at = m[0].length;
      const args = [];
      for (let i = 0; i < Number(m[1]); i++) {
        const l = buf.slice(at).match(/^\$(\d+)\r\n/);
        if (!l || buf.length < at + l[0].length + Number(l[1]) + 2) return;
        at += l[0].length;
        args.push(buf.slice(at, at + Number(l[1])));
        at += Number(l[1]) + 2;
      }
      buf = buf.slice(at);
      const cmd = args[0].toUpperCase();
      log.push(args);
      if (cmd === 'SET' || cmd === 'SETEX') { store.set(args[1], cmd === 'SET' ? args[2] : args[3]); c.write('+OK\r\n'); }
      else if (cmd === 'GET') c.write(bulk(store.get(args[1]) ?? null));
      else if (cmd === 'DEL' || cmd === 'UNLINK') c.write(`:${args.slice(1).filter(k => store.delete(k)).length}\r\n`);
      else if (cmd === 'SCAN') { // in two parts, as a large one answers
        const like = new RegExp(`^${args[3].replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*')}$`);
        const keys = [...store.keys()].filter(k => like.test(k)), half = Math.ceil(keys.length / 2);
        const part = args[1] === '0' ? keys.slice(0, half) : keys.slice(half);
        c.write(`*2\r\n${bulk(args[1] === '0' ? '7' : '0')}*${part.length}\r\n${part.map(bulk).join('')}`);
      } else if (cmd === 'TTL' || cmd === 'PTTL') c.write(`:${store.has(args[1]) ? cmd === 'TTL' ? 600 : 600000 : -2}\r\n`);
      else if (cmd === 'STRLEN') c.write(`:${(store.get(args[1]) ?? '').length}\r\n`);
      else c.write('-ERR unknown command\r\n');
    }
  });
});
await new Promise(r => redis.listen(0, '127.0.0.1', r));
s = await serve(app('edge-redis', {
  'ui/pages/Index.lyncb': INDEX,
  'ui/Api.lyncb': program('KEEP', '       01 WS-K               PIC X(40)   VALUE SPACES.\n       01 WS-V               PIC X(40)   VALUE SPACES.', `           CALL "LYN-PARAM-GET" USING "k" WS-K
           CALL "LYN-CACHE-SET" USING WS-K '"value"' 600
           CALL "LYN-CACHE-GET" USING WS-K WS-V
           CALL "LYN-RES-JSON" USING WS-V${back}`, '*> @Endpoint(GET, "/api/keep/{k}")\n'),
  '.env': `CACHE_DRIVER=redis\nREDIS_HOST=127.0.0.1\nREDIS_PORT=${redis.address().port}\n`,
}), PORT, { env: OFFLINE });
try {
for (const k of ['one', 'two', 'three']) same((await ask(s, `/api/keep/${k}`)).json, 'value', `Redis keeps ${k}`);
check(['one', 'two', 'three'].every(k => store.has(`lyn:cache:${k}`)) && store.size === 5, 'under names that begin with lyn:cache:', [...store.keys()]);
let list = (await get('cache')).json;
same([list.store.toLowerCase().includes('redis'), list.listed, list.entries.map(e => e.key).sort(), list.error], [true, true, ['one', 'three', 'two'], null], "Studio lists Lyn's keys, and nobody else's");
check(list.entries.every(e => e.expiresAt > list.now && e.bytes > 0) && !JSON.stringify(list).includes('value'), 'with their size and end, never what is in them', list);
same((await raw('cache/forget', '{"key":"one"}')).json, { ok: true }, 'Studio takes one out');
check(!store.has('lyn:cache:one') && store.has('lyn:cache:two'), 'and only that one');
same((await raw('cache/flush', '{}')).json, { ok: true }, 'Studio empties the cache');
same([...store.keys()].sort(), ['lyn:cachet', 'session:of-another-program'], 'and leaves what others keep in the same Redis');
check(!log.some(a => /^(FLUSH|KEYS)/i.test(a[0])), 'without FLUSHDB or KEYS', log.map(a => a[0]));
await ask(s, '/api/keep/four');
broken = true;
list = (await get('cache')).json;
same([list.listed, list.entries, typeof list.error], [false, [], 'string'], 'Redis that stops in the middle of an answer: the list says why it is empty');
for (const [action, body] of [['forget', { key: 'four' }], ['flush', {}]]) {
  const r = await post(`cache/${action}`, body);
  same([r.status, typeof r.json.error, store.has('lyn:cache:four')], [500, 'string', true], `and ${action} isn't answered as if it had been done`);
}
} finally { await s.stop(); await new Promise(r => { redis.close(r); redis.closeAllConnections?.(); }); }

/* The same through the network: --host 0.0.0.0 opens the app, not its tools */
const lan = Object.values(networkInterfaces()).flat().find(i => i.family === 'IPv4' && !i.internal)?.address;
if (lan) {
  const p = spawn(LYNCB, ['serve', bare, '--port', String(PORT), '--host', '0.0.0.0'], { stdio: ['ignore', 'pipe', 'pipe'], env: { ...process.env, ...OFFLINE } });
  let said = '';
  for (const o of [p.stdout, p.stderr]) o.on('data', d => said += d);
  try {
    for (let i = 0; i < 400 && !said.includes('Listening on'); i++) await sleep(50);
    const from = (url, headers = {}) => new Promise(ok => http.get({ host: lan, port: PORT, path: url, headers, agent: false }, r => { r.resume(); ok(r.statusCode); }).on('error', e => ok(e.code)));
    same([await from('/'), await from('/_lyn/studio'), await from('/_lyn/admin'), await from(S + 'overview', { Host: 'localhost', 'X-Forwarded-For': '127.0.0.1' }), await from('/_lyn/admin/login', { Host: 'localhost' })], [200, 403, 403, 403, 403], 'from another address of the network only the app answers');
  } finally { p.kill('SIGTERM'); await new Promise(r => p.on('close', r)); }
} else console.log('  this computer is in no network: LEFT OUT');
done('Edge cases');
