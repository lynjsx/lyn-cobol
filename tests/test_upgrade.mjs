// An app of version 0.2.1 with the database it has filled there is started with this one: roles, accounts, a job that waits,
// somebody who is signed in, and a page that is open. The tables are written as 0.2.1 made them, never by this version.
// node tests/test_upgrade.mjs
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { app, ask, check, done, ports, program, rpc, run, same, serve, sleep } from './lib.mjs';

const PORT = await ports(), KEY = 'an-app-key-of-more-than-32-characters';
const OLD = `PRAGMA journal_mode=WAL;
CREATE TABLE lyn_sessions (id TEXT PRIMARY KEY, user_id TEXT NOT NULL DEFAULT '', data TEXT NOT NULL, born INTEGER NOT NULL, seen INTEGER NOT NULL);
CREATE INDEX lyn_sessions_user ON lyn_sessions(user_id);
CREATE TABLE lyn_roles (name TEXT PRIMARY KEY, description TEXT DEFAULT '');
CREATE TABLE lyn_permission_groups (name TEXT PRIMARY KEY, description TEXT DEFAULT '');
CREATE TABLE lyn_permissions (name TEXT PRIMARY KEY, group_name TEXT DEFAULT 'general', description TEXT DEFAULT '');
CREATE TABLE lyn_role_permissions (role_name TEXT NOT NULL, permission_name TEXT NOT NULL, effect TEXT NOT NULL DEFAULT 'allow', PRIMARY KEY (role_name, permission_name));
CREATE TABLE lyn_user_roles (user_id TEXT NOT NULL, role_name TEXT NOT NULL, PRIMARY KEY (user_id, role_name));
CREATE TABLE lyn_user_permissions (user_id TEXT NOT NULL, permission_name TEXT NOT NULL, effect TEXT NOT NULL DEFAULT 'allow', PRIMARY KEY (user_id, permission_name));
CREATE TABLE lyn_permission_audit (id INTEGER PRIMARY KEY AUTOINCREMENT, actor TEXT, action TEXT, target TEXT, detail TEXT, created_at TEXT DEFAULT (datetime('now')));
CREATE TABLE lyn_jobs (id INTEGER PRIMARY KEY AUTOINCREMENT,type TEXT NOT NULL,payload TEXT NOT NULL,status TEXT NOT NULL DEFAULT 'pending',priority INTEGER NOT NULL DEFAULT 0,unique_key TEXT,owner_id TEXT DEFAULT '',attempts INTEGER NOT NULL DEFAULT 0,max_attempts INTEGER NOT NULL DEFAULT 3,progress INTEGER NOT NULL DEFAULT 0,progress_msg TEXT DEFAULT '',result TEXT DEFAULT '',last_error TEXT DEFAULT '',lease TEXT DEFAULT '',lease_until INTEGER NOT NULL DEFAULT 0,available_at INTEGER NOT NULL,created_at INTEGER NOT NULL,updated_at INTEGER NOT NULL);
CREATE UNIQUE INDEX lyn_jobs_unique ON lyn_jobs(unique_key) WHERE unique_key IS NOT NULL AND status IN ('pending','running');
CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT, password_hash TEXT);
CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT);
INSERT INTO users VALUES (1,'Ann','ann@example.com','admin','HASH-ANN'),(2,'Sam','sam@example.com','staff','HASH-SAM');
INSERT INTO lyn_roles VALUES ('admin','All of it'),('lead','Leads'),('member','Writes'),('viewer','Reads');
INSERT INTO lyn_permission_groups VALUES ('general','');
INSERT INTO lyn_permissions (name) VALUES ('*'),('notes.*'),('notes.read');
INSERT INTO lyn_role_permissions (role_name, permission_name) VALUES ('admin','*'),('lead','notes.*'),('viewer','notes.read');
INSERT INTO lyn_user_roles VALUES ('1','admin'),('2','lead');
INSERT INTO lyn_user_permissions VALUES ('2','notes.delete','deny');
INSERT INTO lyn_permission_audit (actor, action, target) VALUES ('system','define_role','admin');
INSERT INTO lyn_jobs (type,payload,status,result,available_at,created_at,updated_at) VALUES ('write_note','["old"]','completed','{}',1,1,1),('write_note','["waited"]','pending','',1,1,1);
INSERT INTO lyn_jobs (type,payload,status,attempts,last_error,available_at,created_at,updated_at) VALUES ('gone','[]','dead',3,'No program',1,1,1);
`;
const none = '       01 WS-N               PIC 9(6)    VALUE 0.';
const page = (name, above) => program(name, none, `           RETURN ( <button onClick={CALL "note"}>page ${name}</button> ).`, above);
const files = {
  'src/pages/Index.lyncb': page('Index', ''),
  'src/pages/Mine.lyncb': page('Mine', '*> @Auth("admin")\n'),
  'src/pages/Notes.lyncb': page('Notes', '*> @Permission("notes.write")\n'),
  'src/pages/Gone.lyncb': page('Gone', '*> @Permission("notes.delete")\n'),
  'src/api.lyncb': [
    program('START-UP', none, `           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT, password_hash TEXT);"
           CALL "LYN-PERM-DEFINE-ROLE" USING "admin" "All of it"
           CALL "LYN-PERM-GRANT-ROLE" USING "lead" "notes.write"
           CALL "LYN-PERM-GRANT-ROLE" USING "lead" "notes.delete"
           CALL "LYN-LIVE-ALLOW" USING "table:notes" "public"
           GOBACK.`, '*> @Init\n'),
    program('note', none, `           CALL "LYN-DB-EXEC" USING "INSERT INTO notes (body) VALUES ('x')" "[]"\n           CALL "LYN-RPC-RETURN-TEXT" USING "ok"\n           GOBACK.`, '*> @Public\n'),
    program('WRITE-NOTE', '       01 WS-B               PIC X(40)   VALUE SPACES.\n       01 WS-ARGS            PIC X(80)   VALUE "[]".', `           CALL "LYN-RPC-ARG-STR" USING 1 WS-B
           CALL "LYN-JSON-ADD" USING WS-ARGS WS-B
           CALL "LYN-DB-EXEC" USING "INSERT INTO notes (body) VALUES (?)" WS-ARGS
           GOBACK.`, '*> @Job("write_note")\n'),
  ].join('\n'),
};
const b64 = b => Buffer.from(b).toString('base64url'), X = { 'X-Lyn-Admin': '1' };
// Somebody who is signed in, as 0.2.1 wrote it: the id in the signed cookie, what it stands for in the table
function session(user) {
  const sid = crypto.randomBytes(32).toString('hex'), now = Math.floor(Date.now() / 1000), pay = b64(JSON.stringify({ _sid: sid, _exp: now + 600000 }));
  const data = JSON.stringify({ _sid: sid, _csrf: 'c'.repeat(48), _born: now, _pwm: crypto.createHash('sha256').update(user.hash).digest('hex').slice(0, 16), _quick: false, _user: { id: user.id, name: user.name, role: user.role } });
  return {
    cookie: `lyn_session=${pay}.${b64(crypto.createHmac('sha256', KEY).update(`lyn-session:lyn_session:${pay}`).digest())}`,
    sql: `INSERT INTO lyn_sessions VALUES ('${crypto.createHash('sha256').update(sid).digest('hex')}','${user.id}','${data}',${now},${now});\n`,
  };
}
const ann = session({ id: 1, name: 'Ann', role: 'admin', hash: 'HASH-ANN' }), sam = session({ id: 2, name: 'Sam', role: 'staff', hash: 'HASH-SAM' });
const old = async name => {
  const dir = app(name, { ...files, 'old.sql': OLD + ann.sql + sam.sql }, { database: 'data/app.sqlite', auth: { table: 'users' } });
  fs.mkdirSync(path.join(dir, 'data'));
  same((await run(['-batch', path.join(dir, 'data/app.sqlite'), `.read ${path.join(dir, 'old.sql')}`], { bin: 'sqlite3' })).out.trim(), 'wal', `${name}: the old database is written`);
  return dir;
};
const sql = async (dir, q) => (await run(['-batch', path.join(dir, 'data/app.sqlite'), '.timeout 5000', q], { bin: 'sqlite3' })).out.trim();

for (const [name, env] of [['upgrade', {}], ['upgrade-live', { APP_ENV: 'production' }]]) {
  const dir = await old(name);
  let s;
  try { s = await serve(dir, PORT, { env: { APP_KEY: KEY, ...env } }); } catch (e) { check(false, `${name}: the first start`, e.message.slice(0, 900)); continue; }
  try {
    check(!/worker ended|signal/.test(s.log), `${name}: it runs at the first start`, s.log);
    same(await sql(dir, 'SELECT rid, name FROM lyn_roles ORDER BY rid'), '1|admin\n2|lead\n3|member\n4|viewer', `${name}: every role has its number after one start`);
    const seen = async (who, url) => (await ask(s, url, { headers: { Cookie: who } })).status;
    same([await seen(ann.cookie, '/'), await seen(ann.cookie, '/mine'), await seen(sam.cookie, '/mine'), await seen('', '/mine')], [200, 200, 403, 401], `${name}: who was signed in still is, as the same account`);
    same([await seen(sam.cookie, '/notes'), await seen(sam.cookie, '/gone'), await seen(ann.cookie, '/gone'), await seen('', '/notes')], [200, 403, 200, 401], `${name}: roles, permissions and denials count as before`);
    for (let i = 0; i < 100 && await sql(dir, 'SELECT status FROM lyn_jobs WHERE id = 2') !== 'completed'; i++) await sleep(50);
    same([await sql(dir, 'SELECT id, status FROM lyn_jobs ORDER BY id'), await sql(dir, 'SELECT body FROM notes')], ['1|completed\n2|completed\n3|dead', 'waited'], `${name}: the job that waited has run, once; the others are as they were`);
    // a page of 0.2.1 is open, whose events had numbers from 1 on
    const from = 40;
    await rpc(s, 'note', [], sam.cookie);
    const live = await ask(s, `/_lyn/live?channels=table:notes&since=${from}`);
    check(live.json?.cursor > from && live.json.events.some(e => e.channel === 'table:notes' && e.payload), `${name}: a page that was open before hears of changes`, live.text.slice(0, 300));
    const signed = await ask(s, '/_lyn/admin/api/rbac', { headers: { ...X, Cookie: sam.cookie } });
    same([signed.status, (await ask(s, '/_lyn/admin/api/rbac', { headers: X })).status], [401, 401], `${name}: the console asks who it is`);
  } finally { await s.stop(); }
}
// The console's Access Control on the old roles, and the command that brings a database up to date before the server starts
{
  const dir = await old('upgrade-console'), m = await run(['migrate', dir], { env: { APP_KEY: KEY } });
  check(m.code === 0 && !/signal/.test(m.out), 'lyncb migrate runs on it', m.out);
  same(await sql(dir, 'SELECT COUNT(*), COUNT(DISTINCT rid) FROM lyn_roles'), '4|4', 'and gives the roles their numbers');
  const s = await serve(dir, PORT, { env: { APP_KEY: KEY, LYN_JOBS: 'off' } });
  try {
    const { cookie } = await ask(s, '/_lyn/admin/api/dev-login', { method: 'POST', headers: { ...X, 'Content-Type': 'application/json' }, body: '{"id":"1"}' });
    const r = (await ask(s, '/_lyn/admin/api/rbac', { headers: { ...X, Cookie: cookie } })).json;
    same(r?.roles?.map(x => [x.id, x.name, x.permissions]), [[1, 'admin', ['*']], [2, 'lead', ['notes.*', 'notes.delete', 'notes.write']], [3, 'member', []], [4, 'viewer', ['notes.read']]], 'Access Control lists the old roles');
  } finally { await s.stop(); }
}
done('Upgrade from 0.2.1');
