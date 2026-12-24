// The two extensions of source files, .lyncb and .lcob: a project of both, a file that is renamed, one component in two
// files, "extension" in lyn.json and what the generators write.   node tests/test_extensions.mjs
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import { pathToFileURL } from 'node:url';
import { LYNCB, app, ask, check, done, hub, program, run, same, serve, sleep, ports } from './lib.mjs';

const PORT = await ports();
const none = '       01 WS-N               PIC 9(6)    VALUE 0.', text = '       01 WS-TEXT            PIC X(40)   VALUE SPACES.';
const shown = (name, above = '') => program(name, `${text}\n       01 WS-HITS            PIC 9(3)    VALUE 0 IS STATE.`, `           CALL "LYN-PROP-GET" USING "text" WS-TEXT
           RETURN ( <b onClick={ADD 1 TO WS-HITS}>${name}: {WS-TEXT} {WS-HITS}</b> ).`, above);
const page = (name, markup) => program(name, none, `           RETURN ( ${markup} ).`);
const plain = html => html.replace(/<!--[^]*?-->/g, '');
const list = (dir, at = '') => fs.readdirSync(path.join(dir, at), { withFileTypes: true }).flatMap(e => e.isDirectory() ? list(dir, path.join(at, e.name)) : [path.join(at, e.name)]).sort();
const sources = dir => list(dir, 'ui').filter(f => /\.(lyncb|lcob)$/.test(f));

/* ---------------- a project of both ---------------- */
const dir = app('extensions', {
  'ui/pages/Layout.lcob': program('Layout', none, '           RETURN ( <main id="own">{children}</main> ).'),
  'ui/pages/Index.lyncb': page('Index', '<Fresh text="from lyncb" />'),
  'ui/pages/blog/Post.lcob': page('Post', '<div><Old text="from lcob" /><Fresh text="too" /></div>'),
  'ui/pages/NotFound.lcob': page('NotFound', '<p>nothing here</p>'),
  'ui/pages/Sale.lcob': program('SALE', none, '           RETURN ( <p>a sale</p> ).', '*> @Route("/offers")\n'),
  'ui/components/Fresh.lcob': shown('Fresh'),
  'ui/components/Old.lyncb': shown('Old'),
  'ui/api.lcob': [
    program('START-UP', none, '           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS teas (id INTEGER PRIMARY KEY, name TEXT);"\n           GOBACK.', '*> @Init\n'),
    program('hello', none, '           CALL "LYN-RES-JSON" USING "{""from"":""lcob""}"\n           GOBACK.', '*> @Endpoint(GET, "/api/hello")\n'),
    program('goes-wrong', '       01 WS-T.\n          05 WS-E            PIC 9(3)    OCCURS 3 TIMES.\n       01 WS-I               PIC 9(3)    VALUE 7.\n       01 WS-S               PIC 9(3)    VALUE 0.', '           MOVE WS-E(WS-I) TO WS-S\n           GOBACK.', '*> @Endpoint(GET, "/api/wrong")\n'),
  ].join('\n'),
  // none of these is a source file: what is in them would not compile
  ...Object.fromEntries(['notes.lcob.txt', 'Old.lcob~', 'Old.LCOB.bak', 'Loud.LCOB', 'Loud2.LYNCB', '.lcob', '.lyncb', 'lcob', 'Card.cob', 'Cardlcob', 'Card.lyn-ui.json'].map(f => [`ui/notes/${f}`, 'not a source file'])),
});
fs.mkdirSync(path.join(dir, 'ui/notes/folder.lcob'));
let r = await run(['check', dir]);
check(r.code === 0, 'a project of both compiles, and only files with exactly these names count', r.out);
const generated = () => list(dir, '.lyn-cache/gen').filter(f => /^\.lyn-cache\/gen\/\d+_/.test(f)).map(f => path.basename(f));
same(generated().filter(f => f.endsWith('.cob')).map(f => f.replace(/^\d+_/, '')), ['api.cob', 'Fresh.cob', 'Old.cob', 'Index.cob', 'Layout.cob', 'NotFound.cob', 'Sale.cob', 'Post.cob'], 'one generated file for each source file');

const s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
const get = async (url, headers = {}) => { for (let i = 0; ; i++) try { return await ask(s, url, { headers }); } catch (e) { if (i > 600) throw e; await sleep(50); } };
const until = async (url, want, what) => { let last; for (let i = 0; i < 600; i++) { last = await get(url); if (want(last)) return check(true, what); await sleep(50); } return check(false, what, `${last.status} ${last.text.slice(0, 500)}\n${s.log.slice(-500)}`); };
// (after a change the server starts again, and a request that comes just then is cut)
const studio = async (action, body, server = s) => {
  const options = { method: body ? 'POST' : 'GET', headers: { 'X-Lyn-Studio': '1', ...(body ? { 'Content-Type': 'application/json' } : {}) }, ...(body ? { body: JSON.stringify(body) } : {}) };
  for (let i = 0; ; i++) try { return await ask(server, `/_lyn/studio/api/${action}`, options); } catch (e) { if (i > 600) throw e; await sleep(50); }
};
try {
  const home = plain((await get('/')).text);
  check(home.includes('<main id="own">') && home.includes('Fresh: from lyncb'), 'a .lcob layout around a .lyncb page with a .lcob component', home);
  const post = plain((await get('/blog/post')).text);
  check(post.includes('<main id="own">') && post.includes('Old: from lcob') && post.includes('Fresh: too'), 'a .lcob page with a component of each', post);
  check((await get('/offers')).text.includes('a sale'), '@Route in a .lcob file');
  r = await get('/nothing', { Accept: 'text/html' });
  check(r.status === 404 && r.text.includes('nothing here'), 'the page for unknown addresses', r.status);
  same((await get('/api/hello')).json, { from: 'lcob' }, 'an endpoint');
  r = await get('/api/wrong', { Accept: 'application/json' });
  check(r.status === 500 && /ui\/api\.lcob:\d+: /.test(r.text), 'a mistake while it runs names the .lcob file and its line', `${r.status} ${r.text}`);

  // Studio: what is listed, given out and written
  r = (await studio('ui/catalog')).json;
  same(r.files, ['ui/api.lcob', 'ui/components/Fresh.lcob', 'ui/components/Old.lyncb', 'ui/pages/Index.lyncb', 'ui/pages/Layout.lcob', 'ui/pages/NotFound.lcob', 'ui/pages/Sale.lcob', 'ui/pages/blog/Post.lcob'], "Studio lists the project's files of both");
  same((await studio('overview')).json.framework.fileExt, '.lyncb', 'without "extension" new files are .lyncb');
  r = (await studio('ui/export', { file: 'ui/components/Fresh.lcob' })).json;
  same([r.ok, r.bundle?.name], [true, 'Fresh'], 'a .lcob component is given out under its name');
  for (const file of ['ui/notes/notes.lcob.txt', 'ui/notes/Old.lcob~', 'ui/notes/Loud.LCOB', 'ui/notes/.lcob']) { r = await studio('ui/export', { file }); same([r.status >= 400, r.json?.bundle], [true, undefined], `${file} isn't given out`); };
  r = (await studio('graph')).json;
  check(JSON.stringify(r).includes('ui/components/Fresh.lcob'), 'the graph has both', JSON.stringify(r).slice(0, 400));

  // a change and a rename reach the server and the page that is open
  const stream = [];
  const reload = http.get(`${s.base}/_lyn/hmr`, x => { x.on('data', d => stream.push(String(d))); x.on('error', () => {}); });
  reload.on('error', () => {});
  for (let i = 0; i < 100 && !stream.length; i++) await sleep(50);
  const fresh = path.join(dir, 'ui/components/Fresh.lcob'), was = fs.readFileSync(fresh, 'utf8');
  fs.writeFileSync(fresh, was.replace('Fresh: ', 'Changed: '));
  await until('/', x => plain(x.text).includes('Changed: from lyncb'), 'a change of a .lcob file is on the page by itself');
  check(stream.length > 0, 'and pages that are open are told', stream);
  reload.destroy();
  fs.writeFileSync(fresh, was.replace('WS-TEXT} ', 'WS-NONE} '));
  await until('/', x => x.status === 500 && /ui\/components\/Fresh\.lcob:\d+: [^]*WS-NONE/.test(x.text), 'a mistake that stops the compiler names the .lcob file');
  r = (await studio('diagnostics')).json;
  check(r.problems?.some(p => p.file === 'ui/components/Fresh.lcob' && p.line > 1), "so do Studio's diagnostics", r);
  fs.writeFileSync(fresh, was);
  await until('/', x => plain(x.text).includes('Fresh: from lyncb'), 'and it goes away again');

  const before = (await studio('routes')).json.pages.map(p => p.path ?? p.pattern ?? p.route).sort();
  fs.renameSync(path.join(dir, 'ui/components/Old.lyncb'), path.join(dir, 'ui/components/Old.lcob'));
  fs.renameSync(path.join(dir, 'ui/pages/Index.lyncb'), path.join(dir, 'ui/pages/Index.lcob'));
  await until('/_lyn/studio/api/ui/catalog', x => x.json?.files?.includes('ui/pages/Index.lcob') && !x.json.files.includes('ui/pages/Index.lyncb'), 'a renamed file is seen');
  same((await studio('routes')).json.pages.map(p => p.path ?? p.pattern ?? p.route).sort(), before, 'a rename changes no address');
  check(plain((await get('/')).text).includes('Fresh: from lyncb') && plain((await get('/blog/post')).text).includes('Old: from lcob'), 'and no page');
  check(before.length >= 3 && before.every(Boolean), 'there were addresses to compare', before);

  // the same component in two files
  fs.writeFileSync(path.join(dir, 'ui/components/Old.lyncb'), shown('Old'));
  await until('/', x => x.status === 500 && x.text.includes('Old.lyncb') && x.text.includes('Old.lcob'), 'the same component in two files is an error that names both');
  fs.unlinkSync(path.join(dir, 'ui/components/Old.lyncb'));
  await until('/', x => x.status === 200, 'one of the two is enough');
} finally { await s.stop(); }

/* ---------------- what the compiler left behind ---------------- */
fs.mkdirSync(path.join(dir, 'ui/deep'));
fs.renameSync(path.join(dir, 'ui/pages/Sale.lcob'), path.join(dir, 'ui/deep/Offer.lcob'));
fs.writeFileSync(path.join(dir, '.lyn-cache/gen/notes.txt'), 'mine');
r = await run(['check', dir]);
same([r.code, generated().filter(f => f.endsWith('.cob')).length, generated().some(f => /Sale/.test(f)), fs.existsSync(path.join(dir, '.lyn-cache/gen/notes.txt'))], [0, 8, false, true], 'nothing generated for a file that is gone stays');
same(generated().filter(f => f.endsWith('.js')).map(f => f.replace(/^\d+_/, '')), ['Fresh.js', 'Old.js'], 'nor of its browser code');
fs.writeFileSync(path.join(dir, 'ui/components/Old.lcob'), page('Old', '<i>nothing to click</i>'));
r = await run(['check', dir]);
same([r.code, generated().filter(f => f.endsWith('.js')).map(f => f.replace(/^\d+_/, ''))], [0, ['Fresh.js']], 'nor of one that needs none any more');

for (const [first, second] of [['Layout.lyncb', 'Layout.lcob'], ['NotFound.lcob', 'NotFound.lyncb'], ['About.lyncb', 'About.lcob']]) for (const names of [['Same', 'Same'], ['One', 'Two']]) {
  const two = app('extensions-two', { 'ui/pages/Index.lyncb': page('Index', '<p>x</p>'), [`ui/pages/${first}`]: page(names[0], '<p>1</p>'), [`ui/pages/${second}`]: page(names[1], '<p>2</p>') });
  r = await run(['check', two]);
  check(r.code !== 0 && r.out.includes(first) && r.out.includes(second), `${first} beside ${second} (${names.join(', ')}) is an error that names both`, r.out);
}

/* ---------------- "extension" in lyn.json ---------------- */
for (const [value, wrong] of [['lcob', false], ['lyncb', false], [null, false], ['php', true], ['.lcob', true], ['LCOB', true], [7, true], [['lcob'], true], ['', true], ['../lcob', true], [true, true]]) {
  const one = app('extensions-key', { 'ui/pages/Index.lyncb': page('Index', '<p>x</p>') }, { extension: value });
  r = await run(['check', one]);
  same([r.code !== 0, r.out.split('"extension" is "lyncb" or "lcob"').length - 1], [wrong, wrong ? 1 : 0], `"extension": ${JSON.stringify(value)} ${wrong ? 'is named once' : 'is right'}`);
}

const SHA = 'e'.repeat(40), RAW = `https://raw.githubusercontent.com/lynjsx/cobol-components/${SHA}/`, github = hub('extensions');
const PILL = shown('Pill', '*> A pill\n'), DOT = shown('Dot');
github.tell({
  'https://api.github.com/repos/lynjsx/cobol-components/commits/main': [200, JSON.stringify({ sha: SHA })],
  [`${RAW}registry.json`]: [200, JSON.stringify({ components: [{ name: 'Pill', file: 'pill/Pill.lyncb', description: 'A pill', category: 'Display' }, { name: 'Dot', file: 'dot/Dot.lcob', description: 'A dot', category: 'Display' }] })],
  [`${RAW}pill/Pill.lyncb`]: [200, PILL], [`${RAW}dot/Dot.lcob`]: [200, DOT],
});
for (const [n, [setting, ext, other]] of [[{ extension: 'lcob' }, 'lcob', 'lyncb'], [{ extension: 'php' }, 'lyncb', 'lcob'], [{}, 'lyncb', 'lcob']].entries()) {
  const made = app(`extensions-made-${ext}`, { 'ui/pages/Index.lyncb': page('Index', '<p>x</p>'), 'ui/api.lyncb': program('START-UP', none, '           CALL "LYN-DB-EXEC-SCRIPT" USING "CREATE TABLE IF NOT EXISTS teas (id INTEGER PRIMARY KEY, name TEXT);"\n           GOBACK.', '*> @Init\n') }, setting);
  r = await run(['ui:add', 'Badge', made]);
  check(r.code === 0 && r.out.includes(`Badge.${ext}`), `lyncb ui:add writes .${ext}`, r.out);
  fs.renameSync(path.join(made, `ui/components/Badge.${ext}`), path.join(made, `ui/components/Badge.${other}`));
  r = await run(['ui:add', 'Badge', made]);
  check(r.code !== 0 && r.out.includes(`Badge.${other} is already there`), `and refuses a component that is there as .${other}`, r.out);
  const w = await serve(made, PORT + 1 + n, { env: { ...github.env, LYN_JOBS: 'off' } });
  const post = async (action, body) => (await studio(action, body, w)).json;
  try {
    same((await post('overview')).framework.fileExt, `.${ext}`, `Studio says .${ext}`);
    const installed = async name => (await post('ui/catalog')).catalog.find(c => c.name === name)?.installed;
    same([await installed('Badge'), await installed('Card')], [true, false], `a component in a .${other} file is there`);
    r = await post('ui/add', { name: 'Badge' });
    check(r.error?.includes(`Badge.${other} is already there`), "Studio's kit refuses it too", r);
    same((await post('ui/add', { name: 'Badge', force: true })).path, `ui/components/Badge.${other}`, 'with Overwrite it replaces that file');
    same((await post('ui/add', { name: 'Card' })).path, `ui/components/Card.${ext}`, 'a new one');
    same((await post('ui/install', { bundle: JSON.stringify({ schema: 'lyn-ui/v1', name: 'Chip', source: shown('Chip') }) })).path, `ui/components/Chip.${ext}`, 'a bundle');
    same((await post('ui/remote/install', { file: 'pill/Pill.lyncb' })).path, `ui/components/Pill.${ext}`, 'a .lyncb component of a repository');
    r = await post('ui/remote/install', { file: 'dot/Dot.lcob' });
    same(r.path, `ui/components/Dot.${ext}`, 'and a .lcob one: the project decides');
    r = await post('ui/remote');
    same(r.items?.map(c => [c.name, c.installed]), [['Pill', true], ['Dot', true]], `the list knows them: ${JSON.stringify(r).slice(0, 300)}`);
    r = await post('ui/crud', { model: 'Tea' });
    same([r.ok, r.path], [true, `ui/pages/Teas.${ext}`], 'the CRUD generator');
    fs.renameSync(path.join(made, `ui/pages/Teas.${ext}`), path.join(made, `ui/pages/Teas.${other}`));
    r = await post('ui/crud', { model: 'Tea' });
    check(r.error?.includes(`Teas.${other} is already there`), 'which refuses a page that is there with the other extension', r);
    same((await post('ui/crud', { model: 'Tea', force: true })).path, `ui/pages/Teas.${other}`, 'or replaces it');
  } finally { await w.stop(); }
  same(sources(made), ['ui/api.lyncb', `ui/components/Badge.${other}`, ...['Card', 'Chip', 'Dot', 'Pill'].map(c => `ui/components/${c}.${ext}`), 'ui/pages/Index.lyncb', `ui/pages/Teas.${other}`], 'never a second file beside the first');
  r = await run(['check', made]);
  same([r.code === 0, r.out.includes('.lyncb:') || r.out.includes('.lcob:')], [setting.extension !== 'php', false], 'and all of it compiles', r.out);
}

/* ---------------- lyncb new ---------------- */
const parent = app('extensions-new', {});
for (const [args, ext] of [[[], 'lyncb'], [['--ext=lcob'], 'lcob'], [['--ext', 'lcob'], 'lcob'], [['--ext=lyncb'], 'lyncb']]) for (const first of [true, false]) {
  const to = path.join(parent, 'shop');
  fs.rmSync(to, { recursive: true, force: true });
  r = await run(['new', ...(first ? [...args, to] : [to, ...args])]);
  same([r.code, JSON.parse(fs.readFileSync(path.join(to, 'lyn.json'))).extension, sources(to)], [0, ext, ['ui/Account', 'ui/components/Tickets', ...['Dashboard', 'Index', 'Layout', 'Login', 'NotFound', 'Register'].map(f => `ui/pages/${f}`)].map(f => `${f}.${ext}`)], `lyncb new ${args.join(' ')}${first ? ' <dir>' : ' (after the folder)'}`);
}
fs.rmSync(path.join(parent, 'shop'), { recursive: true });
r = await run(['new', '--ext=lcob', path.join(parent, 'shop')]);
r = await run(['check', path.join(parent, 'shop')]);
check(r.code === 0, 'a new app of .lcob files compiles', r.out);
check(fs.readFileSync(path.join(parent, 'shop/ui/pages/Index.lcob'), 'utf8').includes('ui/pages/Index.lcob'), 'its first page says its own name');
for (const args of [['--ext=php'], ['--ext='], ['--ext'], ['--ext=.lcob'], ['--ext=LCOB'], ['--size=2']]) {
  r = await run(['new', path.join(parent, 'none'), ...args]);
  same([r.code !== 0, fs.existsSync(path.join(parent, 'none')), /\.lyncb or \.lcob|new doesn't know --(size=2|ext)\b/.test(r.out)], [true, false, true], `lyncb new ${args.join(' ')} writes nothing`);
}
r = await run(['new', '--ext=lcob']);
check(r.code !== 0 && r.out.includes('Usage: lyncb new'), 'without a folder it says how', r.out);

/* ---------------- the language server ---------------- */
const editor = app('extensions-editor', { 'ui/pages/Index.lyncb': page('Index', '<Fresh text="x" />'), 'ui/components/Fresh.lcob': shown('Fresh'), 'ui/components/Old.lyncb': shown('Old') });
const lsp = spawn(LYNCB, ['lsp'], { stdio: ['pipe', 'pipe', 'ignore'] });
let heard = '';
lsp.stdout.on('data', d => heard += d);
const say = (file, code) => {
  const body = JSON.stringify({ jsonrpc: '2.0', method: 'textDocument/didOpen', params: { textDocument: { uri: pathToFileURL(path.join(editor, file)).href, languageId: 'lyncb', version: 1, text: code } } });
  lsp.stdin.write(`Content-Length: ${Buffer.byteLength(body)}\r\n\r\n${body}`);
};
say('ui/pages/Index.lyncb', page('Index', '<Fresh text="x" />'));
say('ui/pages/Next.lcob', page('Next', '<div><Fresh text="x" /><Old text="y" /></div>'));
say('ui/pages/Next.lcob', page('Next', '<Missing />'));
say('ui/components/Old.lcob', shown('Old'));
lsp.stdin.end();
await new Promise(d => lsp.on('close', d));
const told = heard.split(/Content-Length: \d+\r\n\r\n/).filter(Boolean).map(t => JSON.parse(t).params).map(p => [path.basename(p.uri), p.diagnostics.map(d => d.message).join(' | ')]);
same(told.slice(0, 2), [['Index.lyncb', ''], ['Next.lcob', '']], 'the editor finds components of both from both');
check(told[2]?.[1].includes('Missing'), 'and marks a mistake in a .lcob file', told);
check(told[3]?.[1].includes('Old.lyncb'), 'a component that is in a file with the other extension too', told);

for (const d of ['extensions', 'extensions-two', 'extensions-key', 'extensions-made-lcob', 'extensions-made-lyncb', 'extensions-new', 'extensions-editor', 'extensions-bin']) fs.rmSync(path.join(path.dirname(dir), d), { recursive: true, force: true });
fs.rmSync(path.join(path.dirname(dir), 'extensions-bin.json'), { force: true });
done('extensions');
