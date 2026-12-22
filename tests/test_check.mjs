// `lyncb check` names every mistake with its file and line, and says nothing about what is right.
// node tests/test_check.mjs
import { app, check, done, program, run } from './lib.mjs';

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
done('Check');
