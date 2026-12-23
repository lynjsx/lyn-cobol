// The database's file while the app runs: it is damaged and mended, another one is put in its place, it isn't there, or it can't be
// opened when the app starts. What needs it fails and says so; what doesn't works; nothing is written into a file that is gone; and
// when it is well again so is the app, without a restart. Also what a statement without an end may hold up, and who hears of a write.
// node tests/test_database.mjs
import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { app, ask, check, done, ports, program, rpc, run, same, serve, sleep } from './lib.mjs';

const PORT = await ports(), KEY = 'an-app-key-of-more-than-32-characters';
const none = '       01 WS-N               PIC 9(6)    VALUE 0.';
const returns = `           CALL "LYN-RPC-RETURN-TEXT" USING "ok"\n           GOBACK.`;
const call = (name, sql, script) => program(name, none, `           CALL "LYN-DB-EXEC${script ? '-SCRIPT' : ''}" USING "${sql}"${script ? '' : ' "[]"'}\n${returns}`, '*> @Public\n');
const FILES = {
  '.env': `APP_KEY=${KEY}\n`,
  'ui/pages/Index.lyncb': program('Index', none, `           RETURN ( <div><button onClick={CALL "add-note"}>needs none</button>${['sign-in', 'give-back', 'in-a-script', 'or-ignore', 'with-schema', 'in-capitals', 'two-at-once', 'nothing-of-it'].map(f => `\n             <i onClick={CALL "${f}"}>.</i>`).join('')}</div> ).`),
  'ui/pages/Notes.lyncb': program('Notes', '       01 WS-ROWS            PIC X(2000) VALUE SPACES.', `           CALL "LYN-DB-QUERY" USING "SELECT body FROM notes ORDER BY id" "[]" WS-ROWS\n           RETURN ( <p>{WS-ROWS}</p> ).`),
  'ui/pages/Mine.lyncb': program('Mine', none, '           RETURN ( <p>only for Ann</p> ).', '*> @Auth\n'),
  'ui/api.lyncb': [
    program('START-UP', none, `           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS notes (id INTEGER PRIMARY KEY, body TEXT UNIQUE); CREATE TABLE IF NOT EXISTS users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT);"
           CALL "LYN-DB-EXEC-SCRIPT" USING "INSERT OR IGNORE INTO users VALUES (1, 'Ann', 'ann@example.com', 'admin')"
           CALL "LYN-LIVE-ALLOW" USING "table:*" "public"
           GOBACK.`, '*> @Init\n'),
    program('sign-in', none, `           CALL "LYN-AUTH-LOGIN" USING '{"id":1,"name":"Ann","role":"admin"}'\n${returns}`, '*> @Public\n'),
    call('add-note', "INSERT INTO notes (body) VALUES ('from the app ' || (SELECT COUNT(*) FROM notes))"),
    program('give-back', '       01 WS-ROWS            PIC X(200) VALUE SPACES.', `           CALL "LYN-DB-QUERY" USING "INSERT INTO notes (body) VALUES ('from the app ' || (SELECT COUNT(*) FROM notes)) RETURNING id" "[]" WS-ROWS\n${returns}`, '*> @Public\n'),
    call('in-a-script', "INSERT INTO notes (body) VALUES ('from the app ' || (SELECT COUNT(*) FROM notes));", true),
    call('or-ignore', "UPDATE OR IGNORE notes SET body = body || '.'"),
    call('with-schema', "UPDATE main.notes SET body = body || '.'"),
    call('in-capitals', "UPDATE NOTES SET body = body || '.'"),
    call('two-at-once', "UPDATE notes SET body = body || '.'; DELETE FROM users WHERE id = 7", true),
    call('nothing-of-it', "BEGIN; UPDATE notes SET body = body || '.'; ROLLBACK", true),
    program('WRITE-NOTE', none, `           CALL "LYN-DB-EXEC" USING "INSERT INTO notes (body) VALUES ('from the job')" "[]"\n           GOBACK.`, '*> @Job("write_note")\n'),
  ].join('\n'),
};
const config = { database: 'database/app.sqlite', auth: { table: 'users' } };
const sql = (file, q) => run(['-batch', file, '.timeout 5000', q], { bin: 'sqlite3' }).then(r => r.out.trim());
const make = name => { const dir = app(name, FILES, config), db = path.join(dir, 'database/app.sqlite'); fs.mkdirSync(path.dirname(db)); return { dir, db, at: f => path.join(dir, 'database', f) }; };
const studio = (s, a, body, more = {}) => ask(s, `/_lyn/studio/api/${a}`, { method: body ? 'POST' : 'GET', headers: { ...(body && { 'X-Lyn-Studio': '1', 'Content-Type': 'application/json' }), ...more }, body: body && JSON.stringify(body) });
const notes = async (s, more = {}) => { const r = await ask(s, '/notes', { headers: more }); return r.status === 200 ? r.text : r.status; };
const has = async (what, s, text) => { const t = await notes(s); check(String(t).includes(text), what, String(t).slice(0, 600)); };
const GARBAGE = 'this is no database, '.repeat(400);

/* ------------------------------------------------------------ while the app runs ---------------------------------------- */
let { dir, db, at } = make('database-file');
let s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
try {
  const signed = await rpc(s, 'sign-in', []), Cookie = signed.cookie;
  same([signed.status, (await ask(s, '/mine', { headers: { Cookie } })).status], [200, 200], 'signed in');
  await rpc(s, 'add-note', []);
  await has('a note', s, 'from the app 0');

  // Damaged, and then the healthy one put back
  await sql(db, 'PRAGMA wal_checkpoint(TRUNCATE)');
  fs.copyFileSync(db, at('healthy.sqlite'));
  fs.writeFileSync(db, GARBAGE);
  for (const f of ['app.sqlite-wal', 'app.sqlite-shm']) fs.rmSync(at(f), { force: true });
  same(await notes(s), 500, 'a damaged database: what needs it fails');
  const said = await ask(s, '/notes'), away = await ask(s, '/notes', { headers: { 'X-Forwarded-For': '192.0.2.7' } });
  check(/The database can(&#39;|')t be read/.test(said.text) && /not a database/.test(said.text), 'the developer reads why', said.text.slice(0, 900));
  check(away.status === 500 && !/database/i.test(away.text), 'a visitor from elsewhere doesn\'t', away.text.slice(0, 900));
  same([(await ask(s, '/')).status, (await ask(s, '/', { headers: { Cookie } })).status], [200, 200], 'a page that needs none is served, signed in or not');
  const kept = await ask(s, '/', { headers: { Cookie } });
  same(kept.headers['set-cookie'], undefined, 'and nobody is signed out for it: no new cookie');
  const mine = await ask(s, '/mine', { headers: { Cookie } }), stranger = await ask(s, '/mine');
  same([mine.status, stranger.status === 200], [503, false], 'a page for those who are signed in: nobody can tell now');
  same((await rpc(s, 'add-note', [])).status, 500, 'a function that writes doesn\'t say that it did');
  const over = (await studio(s, 'overview')).json;
  same([over.dbConnected, over.tablesCount], [false, 0], 'Studio: not connected');
  check(/not a database/.test((await studio(s, 'db/tables')).json.error), 'and why');
  fs.renameSync(at('healthy.sqlite'), db);
  await has('the healthy one is back: read again, without a restart', s, 'from the app 0');
  same((await ask(s, '/mine', { headers: { Cookie } })).status, 200, 'who was signed in still is');
  check((s.log.match(/file is not a database/g) || []).length <= 3, 'the terminal says it once a minute, not at each request', s.log.slice(-1500));

  // A backup is put in its place by a rename, with a -wal of its own
  await rpc(s, 'add-note', []);
  const other = async (file, text) => { await sql(at(file), `PRAGMA journal_mode=WAL; CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT UNIQUE); INSERT INTO notes (body) VALUES ('${text}')`); };
  await other('backup.sqlite', 'of the backup');
  fs.renameSync(at('backup.sqlite'), db);
  await has('a database put in its place by a rename: its rows', s, 'of the backup');
  same((await rpc(s, 'add-note', [])).status, 200, 'a write');
  same(await sql(db, 'SELECT body FROM notes ORDER BY id'), 'of the backup\nfrom the app 1', 'is in the new file, not in the one that is gone');
  same(await sql(db, 'PRAGMA integrity_check'), 'ok', 'which is sound');
  same(await sql(db, "SELECT COUNT(*) FROM users"), '1', '@Init has made there what the app needs');

  // The accounts can't be read, though the sessions can: nobody is signed out for it
  await sql(db, "INSERT OR IGNORE INTO users VALUES (1, 'Ann', 'ann@example.com', 'admin')");
  const again = (await rpc(s, 'sign-in', [])).cookie, asAnn = () => ask(s, '/mine', { headers: { Cookie: again } });
  same((await asAnn()).status, 200, 'signed in there');
  await sql(db, 'ALTER TABLE users RENAME TO users_away');
  const unsure = await asAnn();
  same([unsure.status === 200, unsure.headers['set-cookie']], [false, undefined], 'while the accounts can\'t be read nobody is let in, and nobody is signed out');
  await sql(db, 'ALTER TABLE users_away RENAME TO users');
  same((await asAnn()).status, 200, 'afterwards the session is as it was');

  // While a write waits for another program's lock, the file is replaced: the write goes to the new one
  for (const [fn, what] of [['add-note', 'a write'], ['give-back', 'a write that gives rows back'], ['in-a-script', 'a script']]) {
    await other('second.sqlite', 'of the second');
    await sql(at('second.sqlite'), 'CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT)');
    const holds = spawn('sqlite3', ['-batch', db], { stdio: ['pipe', 'pipe', 'inherit'] });
    const locked = new Promise(r => holds.stdout.once('data', r));
    holds.stdin.write("BEGIN IMMEDIATE; INSERT INTO notes (body) VALUES ('of the other program'); SELECT 'locked';\n");
    await locked;
    const waits = rpc(s, fn, []);
    await sleep(700);
    fs.renameSync(at('second.sqlite'), db);
    const late = await waits;
    holds.stdin.end('ROLLBACK;\n');
    await new Promise(r => holds.on('close', r));
    same([late.status, await sql(db, 'SELECT body FROM notes ORDER BY id')], [200, 'of the second\nfrom the app 1'], `${what} that waited while the file was replaced`);
  }

  // No file: nobody makes an empty one in its place
  await sql(db, 'PRAGMA wal_checkpoint(TRUNCATE)');
  fs.renameSync(db, at('moved.sqlite'));
  same([await notes(s), (await rpc(s, 'add-note', [])).status, fs.existsSync(db)], [500, 500, false], 'the file is moved away: an error, and no new file');
  check(/isn't there any more/.test((await studio(s, 'db/tables')).json.error), 'Studio says so');
  fs.renameSync(at('moved.sqlite'), db);
  await has('moved back', s, 'of the second');

  // Who hears of a write
  const heard = async (name, ...args) => {
    const before = (await ask(s, '/_lyn/live?channels=table:notes&since=0')).json.cursor;
    const r = name ? await rpc(s, name, []) : await studio(s, 'db/query', ...args);
    const t = (await ask(s, `/_lyn/live?channels=table:notes,table:NOTES,table:OR,table:main,table:users&since=${before}`)).json;
    return [r.status, [...new Set(t.events.map(e => e.channel))].sort()];
  };
  same(await heard('or-ignore'), [200, ['table:notes']], 'UPDATE OR IGNORE notes: the pages with notes hear of it');
  same(await heard('with-schema'), [200, ['table:notes']], 'UPDATE main.notes');
  same(await heard('in-capitals'), [200, ['table:NOTES', 'table:notes']], 'UPDATE NOTES: under both names');
  same(await heard('two-at-once'), [200, ['table:notes', 'table:users']], 'a script of two statements');
  same(await heard('nothing-of-it'), [200, []], 'a script that takes it back');
  same(await heard('', { sql: "UPDATE notes SET body = body || '.'", allowWrite: true }), [200, ['table:notes']], 'Studio\'s SQL Runner');
  same(await heard('', { sql: 'SELECT * FROM notes', allowWrite: true }), [200, []], 'reading tells nobody');

  // A statement without an end
  const endless = 'WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c) SELECT COUNT(*) FROM c';
  let from = Date.now();
  const reads = studio(s, 'db/query', { sql: endless });
  await sleep(300);
  same((await ask(s, '/notes')).status, 200, 'while a query without an end runs, others are answered');
  check(Date.now() - from < 5000, 'at once', `${Date.now() - from} ms`);
  const [read] = await Promise.all([reads]);
  check(read.status >= 400 && /more than 10 seconds/.test(read.json.error), 'it is stopped after 10 seconds', read.text);
  from = Date.now();
  const wrote = await studio(s, 'db/query', { sql: `CREATE TABLE endless AS ${endless}`, allowWrite: true });
  check(wrote.status >= 400 && /more than 10 seconds/.test(wrote.json.error) && Date.now() - from < 20000, 'one that writes too', `${Date.now() - from} ms ${wrote.text}`);
  same([(await ask(s, '/notes')).status, await sql(db, "SELECT COUNT(*) FROM sqlite_master WHERE name = 'endless'")], [200, '0'], 'and the app goes on, with nothing of it');

  // A migration with a COMMIT of its own
  fs.mkdirSync(at('migrations'), { recursive: true });
  fs.writeFileSync(at('migrations/001_a.sql'), 'CREATE TABLE first_one (id INTEGER);\nCOMMIT;\nCREATE TABLE second_one (id INTEGER);\nCREATE TABLE second_one (id INTEGER);\n');
  const moved = await studio(s, 'migrations/run', {});
  check(moved.status >= 400 && /001_a\.sql: BEGIN, COMMIT and ROLLBACK can't stand in a migration/.test(moved.json.error), 'a migration with a COMMIT is refused, by its name', moved.text);
  same(await sql(db, "SELECT COUNT(*) FROM sqlite_master WHERE name LIKE '%_one'"), '0', 'nothing of it stays');
  fs.writeFileSync(at('migrations/001_a.sql'), "CREATE TABLE first_one (id INTEGER);\nCREATE TRIGGER t AFTER INSERT ON first_one BEGIN DELETE FROM first_one WHERE id = 9; END;\n-- COMMIT;\nINSERT INTO first_one VALUES (1);\n");
  same([(await studio(s, 'migrations/run', {})).status, await sql(db, 'SELECT COUNT(*) FROM first_one')], [200, '1'], 'the BEGIN of a trigger may');
} finally { await s.stop(); }

/* ------------------------------------------------------------ when the app starts --------------------------------------- */
for (const [what, spoil, mend] of [
  ['a folder', d => fs.mkdirSync(d), d => fs.rmdirSync(d)],
  ['garbage', d => fs.writeFileSync(d, GARBAGE), async d => { await sql(`${d}.new`, 'PRAGMA journal_mode=WAL'); fs.renameSync(`${d}.new`, d); }],
  ...(process.getuid?.() === 0 ? [] : [['a file nobody may read', d => { fs.writeFileSync(d, ''); fs.chmodSync(d, 0); }, d => fs.chmodSync(d, 0o644)]]),
]) for (const env of [{}, { APP_ENV: 'production' }]) {
  const where = `${what}${env.APP_ENV ? ', in production' : ''}`;
  ({ dir, db, at } = make('database-start'));
  spoil(db);
  const once = await run(['queue:work', dir, '--once'], { env });
  same([once.code, /can't be read/.test(once.out)], [1, true], `${where}: queue:work --once says so and fails`);
  const migrate = await run(['migrate', dir], { env });
  same([migrate.code !== 0, /can't be read|not a database|unable to open/.test(migrate.out)], [true, true], `${where}: migrate too`);
  s = await serve(dir, PORT, { env });
  try {
    check(/The database .*database\/app\.sqlite can't be read: .*The app starts without it/.test(s.log), `${where}: the app starts and says it`, s.log);
    same([(await ask(s, '/')).status, (await ask(s, '/', { headers: { Cookie: 'lyn_session=eyJfc2lkIjoiMCJ9.x' } })).status, await notes(s)], [200, 200, 500], 'a page that needs none works, one that needs it fails');
    if (!env.APP_ENV) { const t = await studio(s, 'db/tables'); same([t.status, (await studio(s, 'overview')).json.dbConnected, !!t.json.error], [500, false, true], 'Studio says why'); }
    await mend(db);
    same([String(await notes(s)).includes('<p>[]</p>'), (await rpc(s, 'add-note', [])).status], [true, 200], 'mended: it works without a restart, with the tables that @Init makes');
    await has('and the row is there', s, 'from the app 0');
    check(/The database is there again/.test(s.log), 'the terminal says so');
    await sql(db, `INSERT INTO lyn_jobs (type, payload, status, available_at, created_at, updated_at) VALUES ('write_note', '[]', 'pending', 1, 1, 1)`);
    for (let i = 0; i < 40 && !String(await notes(s)).includes('from the job'); i++) await sleep(100);
    await has('jobs run again too', s, 'from the job');
  } finally { await s.stop(); }
}
done('The database\'s file');
