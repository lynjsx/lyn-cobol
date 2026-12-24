// The documentation is true: programs in it compile, and every call, command and setting it names exists. The same for
// the Admin Console's guide (runtime/port/admin-docs.json) and the texts Studio and the console show (src/c/lyn_devtools.c).
// node tests/test_docs.mjs
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { LYNCB, ROOT, app, check, done, run, same } from './lib.mjs';

const read = f => fs.readFileSync(path.join(ROOT, f), 'utf8');
const docs = ['README.md', 'SECURITY.md', 'llms.txt', ...fs.readdirSync(path.join(ROOT, 'docs')).map(f => `docs/${f}`)];
const source = fs.readdirSync(path.join(ROOT, 'src/c')).map(f => read(`src/c/${f}`)).join('\n');
const calls = new Set([...read('src/c/lyn_compiler.c').matchAll(/\{"(LYN-[A-Z0-9-]+)","[A-Za-z]*"\}/g)].map(m => m[1]));
const page = `       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       PROCEDURE DIVISION.\n           RETURN ( <p>x</p> ).\n       END PROGRAM Index.\n`;

let programs = 0;
const queue = [];
for (const f of docs) {
  const text = read(f);
  for (const [, code] of text.matchAll(/```cobol\n([^]*?)```/g)) {
    const n = programs++;
    queue.push(async () => {
      const r = await run(['check', app(`docs-${n % 4}-${n}`, { 'ui/pages/Index.lyncb': page, [code.match(/^\*> (ui\/\S+\.lyncb)\n/)?.[1] || (code.includes('@Route') ? 'ui/pages/Example.lyncb' : 'ui/Example.lyncb')]: code }, { database: 'database/app.sqlite' })]);
      check(r.code === 0, `${f}: program ${code.match(/PROGRAM-ID\. ([\w-]+)/)?.[1]} compiles`, r.out);
    });
  }
  const gone = f === 'docs/upgrading.md' ? ['LYN-QUEUE-COMPLETE'] : [];
  same([...new Set(text.match(/\bLYN-[A-Z0-9]+(?:-[A-Z0-9]+)+/g) || [])].filter(c => !calls.has(c) && !gone.includes(c)), [], `${f}: every call exists`);
  same([...new Set([...text.matchAll(/lyncb (new|[a-z]+:[a-z]+|serve|check|list|lsp|build|test|dev|clear|version|help|migrate)\b/g)].map(m => m[1]))].filter(c => !source.includes(`{"${c}", `)), [], `${f}: every command exists`);
  same([...new Set(text.match(/\b(?:LYN|APP|MAIL|SMTP|REDIS|CACHE|TRUSTED)_[A-Z0-9_]+/g) || [])].filter(c => !source.includes(`"${c}"`)), [], `${f}: every setting exists`);
  for (const [, to, at] of text.matchAll(/\]\(([^)#:]+)#([^)]+)\)/g)) check(read(path.join(path.dirname(f), to)).split('\n').some(l => /^#+ /.test(l) && l.replace(/^#+ /, '').toLowerCase().replace(/[^a-z0-9 -]/g, '').replaceAll(' ', '-') === at), `${f}: link to ${to}#${at}`);
  for (const [, to] of text.matchAll(/\]\(([^)#:]+)\)/g)) check(fs.existsSync(path.join(ROOT, path.dirname(f), to)), `${f}: link to ${to}`);
}

/* ---- The Admin Console's guide and the texts of Studio and the console ---- */
const sigs = Object.fromEntries([...read('src/c/lyn_compiler.c').matchAll(/\{"(LYN-[A-Z0-9-]+)","([A-Za-z]*)"\}/g)].map(m => [m[1], m[2]]));
const annotations = new Set([...read('src/c/lyn_parse.c').matchAll(/^\s*\{"([A-Za-z]+)", A_/gm)].map(m => m[1]));
const unhtml = t => t.replace(/<[^>]+>/g, '').replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&#39;/g, "'").replace(/&amp;/g, '&');
const guide = JSON.parse(read('runtime/port/admin-docs.json'));
const devtools = read('src/c/lyn_devtools.c');
const texts = Object.fromEntries([...devtools.slice(devtools.indexOf('LynVal *lyn_port_studio_text(void)'), devtools.indexOf('LynVal *lyn_port_admin_docs(void)'))
  .matchAll(/\{"(\w+)",\s*((?:"(?:[^"\\]|\\.)*"\s*)+)\}/g)].map(m => [m[1], [...m[2].matchAll(/"((?:[^"\\]|\\.)*)"/g)].map(x => JSON.parse(`"${x[1]}"`)).join('')]));
check(['envEmpty', 'cacheEmpty', 'queueEmpty', 'accountsEmpty', 'emptyCode', 'groupSnippet', 'rbacNoPermissions'].every(k => texts[k]), 'the texts were found', Object.keys(texts));
/** Every call is one there is; a CALL in a line of text has as many values as it takes; every annotation, command and setting exists */
function callsAreRight(text, where) {
  same([...new Set(unhtml(text).match(/\bLYN-[A-Z0-9]+(?:-[A-Z0-9]+)+/g) || [])].filter(c => !sigs[c]), [], `${where}: every call exists`);
  for (const [, code] of text.matchAll(/<code>([^<]*)<\/code>/g)) {
    const m = unhtml(code).match(/^CALL "(LYN-[A-Z0-9-]+)"(?: USING (.*))?$/);
    if (m) check([...(m[2] ?? '').matchAll(/"[^"]*"|'[^']*'|\S+/g)].length === sigs[m[1]]?.length, `${where}: ${unhtml(code)} has the values ${m[1]} takes (${sigs[m[1]]})`);
  }
  const words = text.replace(/<[^>]+>/g, ' ').replace(/&gt;/g, '>');
  same([...new Set([...words.matchAll(/\*> @([A-Za-z]+)/g)].map(m => m[1]))].filter(a => !annotations.has(a)), [], `${where}: every annotation exists`);
  same([...new Set([...words.matchAll(/lyncb (new|[a-z]+:[a-z]+|serve|check|list|build|test|dev|clear|version|help|migrate)\b/g)].map(m => m[1]))].filter(c => !source.includes(`{"${c}", `)), [], `${where}: every command exists`);
  same([...new Set(words.match(/\b(?:LYN|APP)_[A-Z0-9_]+/g) || [])].filter(c => !source.includes(`"${c}"`)), [], `${where}: every setting exists`);
}
/** A lyn.json in which lyncb check finds nothing wrong (it fails on a key of the wrong type) */
function configIsRight(config, where) {
  const n = programs++;
  queue.push(async () => {
    const r = await run(['check', app(`docs-${n % 4}-${n}`, { 'ui/pages/Index.lyncb': page }, { database: 'database/app.sqlite', ...config })]);
    check(r.code === 0, `${where}: lyn.json is right`, r.out);
  });
}
/** Programs that compile together, each where it belongs: a component, a page or a server program; config is lyn.json */
const fileOf = code => {
  const name = code.match(/PROGRAM-ID\. ([\w-]+)/)?.[1];
  return /@Route/.test(code) ? `ui/pages/${name}.lyncb` : /^\s+RETURN \(/m.test(code) ? `ui/components/${name}.lyncb` : `ui/api/${name}.lyncb`;
};
function compiles(codes, where, config = {}) {
  const n = programs++;
  const files = Object.fromEntries(codes.map(c => [fileOf(c), c]));
  queue.push(async () => {
    const r = await run(['check', app(`docs-${n % 4}-${n}`, { 'ui/pages/Index.lyncb': page, ...files }, { database: 'database/app.sqlite', ...config })]);
    check(r.code === 0 && Object.keys(files).length === codes.length, `${where}: ${codes.map(c => c.match(/PROGRAM-ID\. ([\w-]+)/)?.[1]).join(', ')} compile${config.admin ? ', with the lyn.json' : ''}`, r.out);
  });
}
const fragments = {};
const fragment = (text, where) => {
  for (const [, frag] of unhtml(text).matchAll(/("(?:auth|database|admin|name)": (?:"[^"]*"|\{(?:[^{}]|\{[^{}]*\})*\}))/g)) {
    try { Object.assign(fragments, JSON.parse(`{${frag}}`)); } catch { if (!frag.includes('...')) check(false, `${where}: ${frag} is JSON`); }
  }
};
let samples = 0;
for (const section of guide.sections) {
  const where = `Admin Docs, ${section.id}`;
  callsAreRight(section.html, where);
  const codes = [], config = {};
  for (const [, html] of section.html.matchAll(/<pre[^>]*>([^]*?)<\/pre>/g)) {
    const code = unhtml(html);
    samples++;
    check(!/\{\{/.test(code) && !/^\s*\.\.\.\s*$/m.test(code), `${where}: sample ${samples} is whole`);
    if (code.startsWith('{')) Object.assign(config, JSON.parse(code));
    else if (code.startsWith('#')) { /* .env: settings that exist, a lyn.json part, a call, and the hash lyncb admin:hash makes */
      fragment(code, where);
      for (const [, key] of code.matchAll(/^([A-Z_]+)=/gm)) check(source.includes(`"${key}"`), `${where}: ${key} exists`);
      const line = spawnSync(LYNCB, ['admin:hash'], { input: 'a long and secret passphrase\n', encoding: 'utf8' }).stdout.trim();
      const sample = code.match(/^LYN_ADMIN_PASSWORD_HASH='([^']*)'$/m)?.[1] ?? '';
      check(sample.endsWith('...') && line.startsWith(`LYN_ADMIN_PASSWORD_HASH='${sample.slice(0, -3)}`) && line.length > 80, `${where}: the hash is what lyncb admin:hash prints`, `${sample} / ${line}`);
      check((code.match(/^LYN_ADMIN_PASSWORD='([^']*)'$/m)?.[1] ?? '').length >= 10, `${where}: the plain password is 10 characters or more`);
      check((code.match(/^LYN_ADMIN_TOKEN=(\S+)$/m)?.[1] ?? '').length >= 32, `${where}: the token is 32 characters or more`);
      for (const [, url] of code.matchAll(/https?:\/\/[^/\s]+(\/\S*)/g)) check(url.startsWith('/_lyn/admin/api/') && read('src/c/lyn_admin.c').includes(`"${url.slice('/_lyn/admin/api/'.length)}"`), `${where}: ${url} is the console's`);
    } else codes.push(code);
  }
  if (codes.length) compiles(codes, where, config);
  else if (Object.keys(config).length) configIsRight(config, where);
  for (const [, frag] of section.html.matchAll(/<code>([^<]*)<\/code>/g)) fragment(frag, where);
}
check(samples >= 18, 'the guide\'s samples were found', samples);
/* the hash in the guides is the one lyncb admin:hash prints, cut short */
const printed = spawnSync(LYNCB, ['admin:hash'], { input: 'a long and secret passphrase\n', encoding: 'utf8' }).stdout.trim();
for (const f of docs) for (const [, shown] of read(f).matchAll(/LYN_ADMIN_PASSWORD_HASH='([^']*)\.\.\.'/g)) check(printed.startsWith(`LYN_ADMIN_PASSWORD_HASH='${shown}`), `${f}: the hash ${shown}... is what lyncb admin:hash prints`, printed);
/* what the guide counts: "All 10 settings", "12 keys + 2 old names" */
const attributes = guide.sections.find(s => s.id === 'attributes').html;
const tableAfter = (html, title) => html.slice(html.indexOf(title)).split('</table>')[0];
const settings = tableAfter(attributes, 'Configuring the Console');
check(settings.includes('All 10 settings') && (settings.match(/<tr><td>/g) || []).length === 10, 'Admin Docs: 10 settings', (settings.match(/<tr><td>/g) || []).length);
const keys = tableAfter(attributes, 'Annotation Reference');
const keyRows = [...keys.matchAll(/<tr><td><code>(\w+)<\/code>/g)].map(m => m[1]);
check(keys.includes('12 keys + 2 old names') && keyRows.length === 14, 'Admin Docs: 12 keys + 2 old names', keyRows);
for (const k of keyRows) check(read('src/c/lyn_admin.c').includes(`"${k}"`), `Admin Docs: the key ${k} is read`);

for (const [k, text] of Object.entries(texts)) { callsAreRight(text, `text ${k}`); fragment(text, `text ${k}`); }
compiles([texts.emptyCode], 'emptyCode');
/* a tab's snippet, filled in as admin.html does, for names a group= can have */
const slug = name => name.replace(/[^A-Za-z0-9]+/g, ' ').trim().toLowerCase().replace(/ /g, '-') || 'general';
const groups = ['Users', 'Users & Team', 'Ops \\ Night', '2024 Reports', 'Équipe', '!!!', "It's ok", 'Customer Relationship Management Reports and Operations for the Whole Team'];
const filled = groups.map((name, i) => texts.groupSnippet.replace(/\{(name|nameJson|iconJson|order|descriptionJson|nextOrder|slug|slugIdent)\}/g, (m, k) => ({
  name, nameJson: JSON.stringify(name), iconJson: '"folder"', order: '1', descriptionJson: '""', nextOrder: String((i + 1) * 10), slug: slug(name), slugIdent: slug(name).replace(/[^a-z0-9]+/g, '_'),
})[k]));
check(filled.every((f, i) => f.includes(`group="${groups[i]}"`) && !/\{\w+\}/.test(f)), 'groupSnippet: filled in, the group as it is', filled[2]);
compiles([filled.join('\n')], 'groupSnippet');
configIsRight(fragments, 'the lyn.json parts in the guide and the texts');
check(Object.keys(fragments).sort().join() === 'admin,auth,database', 'the lyn.json parts were found', Object.keys(fragments));

await Promise.all([1, 2, 3, 4].map(async () => { while (queue.length) await queue.shift()(); }));
check(programs >= 50, 'the programs were found', programs);
for (const f of ['llms.txt', 'docs/reference.md']) same([...calls].filter(c => !read(f).includes('`' + c + '`') && !(f === 'llms.txt' && read(f).includes(c))), [], `${f} has every call`);
const examples = docs.map(f => [...read(f).matchAll(/```(?:cobol|cobol kit|text)\n([^]*?)```/g)].map(m => m[1]).join('')).join('');
const low = ['LYN-COBOL-VERSION', 'LYN-HTML-ESCAPE-CHK', 'LYN-AMORT-CALC', 'LYN-PAYROLL-CALC', 'LYN-ROSTER-PAYROLL', 'LYN-CHECK-CRLF', 'LYN-CHECK-REDIRECT', 'LYN-CHECK-DOTFILE'];
same([...calls].filter(c => !low.includes(c) && !examples.includes(`"${c}"`)), [], 'every call has an example');
const linked = read('docs/README.md');
same(docs.filter(f => f.startsWith('docs/') && f !== 'docs/README.md' && !linked.includes(`](${f.slice(5)})`)), [], 'docs/README.md links to every guide');
done('Documentation');
