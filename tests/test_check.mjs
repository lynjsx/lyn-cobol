// `lyncb check` names every mistake with its file and line, and says nothing about what is right.
// node tests/test_check.mjs
import fs from 'node:fs';
import path from 'node:path';
import { ROOT, app, check, done, program, run } from './lib.mjs';

const field = '       01 WS-N               PIC 9(4)    VALUE 1 IS STATE.';
const page = (markup, above = '', before = '') => program('Index', field, `${before}           RETURN ( ${markup} ).`, above);
const wrong = {
  'an unknown field': [page('<p>{WS-MISSING}</p>'), /:7: WS-MISSING isn't declared/],
  'an unknown field in an event': [page('<p onClick={ADD 1 TO WS-MISSING}>x</p>'), /:7: .*WS-MISSING/],
  'an unknown component': [page('<Nope />'), /:7: There is no component Nope/],
  'an unknown function': [page('<p onClick={CALL "nope"}>x</p>'), /:7: There is no program or function nope/],
  'an unknown host call': [page('<p>x</p>', '', '           CALL "LYN-PAGE-TITEL" USING "x"\n'), /:7: .*LYN-PAGE-TITEL/],
  'a tag that is not closed': [page('<p><b>x</p>'), /:7: /],
  'a misspelled guard': [page('<p>x</p>', '*> @Permision("a")\n'), /:1: There is no annotation @Permision/],
  'a permission nobody has': [page('<p>x</p>', '*> @Permission("a.b")\n'), /:1: No role has the permission "a\.b"/],
  'COBOL that cobc refuses': [page('<p>x</p>', '', '           MOVE 1 TO\n'), /:[78]: /],
  'two programs with one name': [page('<p>x</p>') + page('<p>y</p>'), /:\d+: .*Index/],
};
for (const [what, [text, message]] of Object.entries(wrong)) {
  const r = await run(['check', app('check', { 'src/pages/Index.lyncb': text })]);
  check(r.code === 1 && r.out.split('\n').some(l => /Index\.lyncb:\d+: /.test(l) && message.test(l)), `reports ${what}`, r.out);
}
const right = app('check', { 'src/pages/Index.lyncb': page('<p onClick={ADD 1 TO WS-N}>{WS-N}</p>') });
check((await run(['check', right])).out.startsWith('OK'), 'and nothing about a right page');
// The text of a page isn't COBOL: an apostrophe begins no string, and a line may start with a word of COBOL
const words = app('check-words', { 'src/pages/Index.lyncb': program('Index', field, `           RETURN (
               <div>
                   {/* it's a note, "really */}
                   <p>
                       COPY what you don't have.
                       MOVE it "here
                       COPY notes.
                   </p>
                   <input pattern="\\d+\\.\\w" title="a \\"b\\"" />
                   {WS-N = 1 ? <input pattern='\\d\\s' /> : null}
                   <button onClick={ADD 1 TO WS-N}>it's {WS-N}</button>
               </div>
           ).`) });
const wordy = await run(['check', words]);
check(wordy.code === 0 && wordy.out.startsWith('OK'), 'the words of a page are no COBOL', wordy.out);
const said = (await run(['studio:demo', words])).out;
check(/COPY what you don't have\.\s+MOVE it "here\s+COPY notes\./.test(said.replace(/&#39;/g, "'").replace(/&quot;/g, '"')), 'and stay as they are', said.slice(0, 600));
check(said.includes('pattern="\\d+\\.\\w"') && said.includes('pattern="\\d\\s"') && said.includes('title="a &quot;b&quot;"'), 'a backslash in quoted text stays', said.slice(0, 900));
check(!said.includes('a note'), 'a comment is left out');
const lost = await run(['check', app('check-copy', { 'src/pages/Index.lyncb': program('Index', `${field}\n       COPY "nowhere.cpy".`, '           RETURN ( <p>x</p> ).') + '       COPY some thing\n' })]);
check(lost.code === 1 && /no file nowhere\.cpy/.test(lost.out) && /Write COPY on one line/.test(lost.out), 'a COPY outside the markup is still read', lost.out);
const later = program('FIRST-ONE', field.replace(' IS STATE', ''), '           GOBACK.') + program('SECOND-ONE', '       01 WS-T               PIC X(9)    VALUE "abc".\n       01 WS-L               BINARY-LONG VALUE 0.', '           COMPUTE WS-L = FUNCTION LENGTH(FUNCTION TRIM(WS-T)) * 2\n           GOBACK.');
const sums = await run(['check', app('check-later', { 'src/pages/Index.lyncb': page('<p>x</p>'), 'src/Later.lyncb': later })]);
check(sums.code === 0, 'only the second program of a file calculates', sums.out);
// studio:demo is Studio's: it prints a demo app's page / from a process of its own
const usage = await run(['studio:demo']);
check(usage.code === 1 && /Usage: lyncb studio:demo/.test(usage.out), 'studio:demo without a folder says how', usage.out);
const drawn = await run(['studio:demo', right]);
check(drawn.code === 0 && /<!DOCTYPE html>/.test(drawn.out) && /<p[^>]*>(<!--pe:t:0-->)?1<\/p>/.test(drawn.out), 'studio:demo prints the page', drawn.out.slice(0, 300));
const broken = await run(['studio:demo', app('check-demo', { 'src/pages/Index.lyncb': page('<p><b>x</p>') })]);
check(broken.code === 3 && !/<!DOCTYPE/.test(broken.out), 'studio:demo of a page that does not compile: 3, and no page', broken.out.slice(0, 300));
const kit = (await run(['ui:list'])).out.match(/^ +\w+/gm).map(x => x.trim());
check(kit.length >= 9, 'the kit has components', kit);
for (const name of kit) { const r = await run(['ui:add', name, right]); check(r.code === 0, `ui:add ${name}`, r.out); }
const all = await run(['check', right]);
check(all.code === 0, 'the whole kit compiles', all.out);
check((await run(['ui:add', kit[0], right])).code !== 0, 'ui:add leaves a file that exists alone');
// A key of the wrong type in lyn.json is a problem of lyn.json: named, and the check fails (as lyn check in lyn-php)
const keyed = await run(['check', app('check-key', { 'ui/pages/Index.lyncb': page('<p>x</p>') }, { database: 'database/app.sqlite', pages: 7, navigation: 'fast' })]);
check(keyed.code === 1 && /lyn\.json:1: "pages" is a folder path, or false for none \[CONFIG\]/.test(keyed.out) && /lyn\.json:1: "navigation" is "spa" or "mpa"/.test(keyed.out) &&
  !/default is used/.test(keyed.out) && !/^OK/m.test(keyed.out), 'a key of the wrong type stops lyncb check, by name', keyed.out);
// The generators write the lowercase folders, as their names are written (also on a disk that ignores case)
const fresh = path.join(ROOT, 'build/tmp/check-new');
fs.rmSync(fresh, { recursive: true, force: true });
check((await run(['new', fresh])).code === 0, 'lyncb new');
const names = dir => fs.existsSync(dir) ? fs.readdirSync(dir).sort() : [];
check(['components', 'pages'].every(d => names(path.join(fresh, 'ui')).includes(d)) && names(path.join(fresh, 'database')).includes('migrations'),
  'lyncb new: ui/pages, ui/components, database/migrations', [names(path.join(fresh, 'ui')), names(path.join(fresh, 'database'))]);
check((await run(['check', fresh])).code === 0, 'and it compiles');
const bare = app('check-bare', { 'ui/pages/Index.lyncb': page('<p>x</p>') }, { database: 'database/app.sqlite' });
const added = await run(['ui:add', 'Card', bare]);
check(added.code === 0 && names(path.join(bare, 'ui')).join() === 'components,pages' && names(path.join(bare, 'ui/components')).includes('Card.lyncb') &&
  /App\.Components/.test(added.out), 'ui:add makes ui/components when it isn\'t there', [added.out, names(path.join(bare, 'ui'))]);
check((await run(['check', bare])).code === 0, 'and the app compiles with it');
const parts = app('check-parts', { 'app/screens/Index.lyncb': page('<p>x</p>') }, { database: 'database/app.sqlite', sources: ['app'], pages: 'app/screens', components: 'app/parts' });
const there = await run(['ui:add', 'Card', parts]);
check(there.code === 0 && names(path.join(parts, 'app/parts')).includes('Card.lyncb') && !fs.existsSync(path.join(parts, 'ui')), 'ui:add writes into lyn.json\'s "components"', there.out);
fs.rmSync(fresh, { recursive: true, force: true });
// lyncb migrate: the migrations folder, as Studio's Migrations tab runs it; lyncb list: what the app has
const mig = app('check-migrate', { 'ui/pages/Index.lyncb': page('<p>x</p>'), 'database/migrations/001_notes.sql': 'CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT);\n-- down\nDROP TABLE notes;\n' }, { database: 'database/app.sqlite' });
const mrun = (...a) => run(['migrate', mig, ...a]);
let m = await mrun('--status');
check(m.code === 0 && /pending +001_notes\.sql/.test(m.out), 'migrate --status: pending', m.out);
m = await mrun();
check(m.code === 0 && /^Migrated 001_notes\.sql$/m.test(m.out), 'migrate', m.out);
m = await mrun();
check(m.code === 0 && /Nothing to migrate/.test(m.out), 'migrate again: nothing', m.out);
m = await mrun('--status');
check(m.code === 0 && /ran +001_notes\.sql/.test(m.out), 'migrate --status: ran', m.out);
m = await mrun('--rollback');
check(m.code === 0 && /^Rolled back 001_notes\.sql$/m.test(m.out), 'migrate --rollback', m.out);
m = await mrun('--rollback');
check(m.code === 0 && /Nothing to roll back/.test(m.out), 'roll back again: nothing', m.out);
fs.writeFileSync(path.join(mig, 'database/migrations/002_broken.sql'), 'CREATE TABL nope;\n');
m = await mrun();
check(m.code === 1 && /Nothing was changed: 002_broken\.sql/.test(m.out), 'a broken migration: nothing changed, status 1', m.out);
m = await mrun('--status');
check(/pending +001_notes\.sql/.test(m.out) && /pending +002_broken\.sql/.test(m.out), 'and both are still pending (one transaction)', m.out);
m = await mrun('--nope');
check(m.code === 1 && /migrate doesn't know --nope/.test(m.out), 'migrate --nope: says how', m.out);
fs.rmSync(path.join(mig, 'database/migrations'), { recursive: true, force: true });
m = await mrun('--status');
check(m.code === 0 && /No migrations in database\/migrations/.test(m.out), 'no migrations folder', m.out);
const brokenApp = app('check-migrate-broken', { 'ui/pages/Index.lyncb': page('<p><b>x</p>') }, { database: 'database/app.sqlite' });
m = await run(['migrate', brokenApp]);
check(m.code === 1 && /Index\.lyncb:\d+: /.test(m.out), 'migrate of an app that does not compile: its errors, status 1', m.out);
const listed = await run(['list', right]);
check(listed.code === 0 && /^App: check$/m.test(listed.out) && /Pages \(1\):/.test(listed.out) && /Jobs: 0, admin views: 0, scheduled programs: 0/.test(listed.out), 'lyncb list', listed.out);
done('Check');
