// `lyncb check` names every mistake with its file and line, and says nothing about what is right.
// node tests/test_check.mjs
import { app, check, done, program, run } from './lib.mjs';

const field = '       01 WS-N               PIC 9(4)    VALUE 1 IS STATE.';
const page = (markup, above = '', before = '') => program('Index', field, `${before}           RETURN ( ${markup} ).`, above);
const more = `${field}
       01 WS-D               PIC 9(4)    VALUE 0 IS STATE.
          88 D-DONE          VALUE 9.
       01 WS-C               PIC 9(4)    VALUE 0 IS CONTEXT "c".`;
const state = (body, markup, after = '') => program('Index', more, `           ${body}\n           RETURN ( ${markup} ).${after}`);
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
  'state that is computed and changed by an event': [state('COMPUTE WS-D = WS-N * 2', '<p onClick={ADD 1 TO WS-N; MOVE 1 TO WS-D}>{WS-D}</p>'), /:11: .*state variable "WS-D" is computed in the component body and also changed in an event handler\. Change it in one place/],
  'the same in a paragraph that an event performs': [state('IF WS-N > 2 MOVE 1 TO WS-D END-IF', '<p onClick={PERFORM CLEAR-IT}>{WS-D}</p>', '\n       CLEAR-IT.\n           MOVE 0 TO WS-D.'), /:13: .*state variable "WS-D" is computed/],
  'the same with a condition name': [state('IF WS-N > 2 MOVE 1 TO WS-D END-IF', '<p onClick={SET D-DONE TO TRUE}>{WS-D}</p>'), /:11: .*state variable "WS-D" is computed/],
  'state that changes after something was worked out from it': [state('COMPUTE WS-D = WS-N + 1\n           MOVE 5 TO WS-N', '<p onClick={ADD 1 TO WS-N}>{WS-D}{WS-N}</p>'), /:11: .*WS-N changes here after something was worked out from it/],
  'context that follows state': [state('MOVE WS-N TO WS-C', '<p onClick={ADD 1 TO WS-N}>{WS-C}</p>'), /:10: .*WS-C is IS CONTEXT, so only events change it/],
  'two programs with one name': [page('<p>x</p>') + page('<p>y</p>'), /:\d+: .*Index/],
};
for (const [what, [text, message]] of Object.entries(wrong)) {
  const r = await run(['check', app('check', { 'src/pages/Index.lyncb': text })]);
  check(r.code === 1 && r.out.split('\n').some(l => /Index\.lyncb:\d+: /.test(l) && message.test(l)), `reports ${what}`, r.out);
}
const right = app('check', { 'src/pages/Index.lyncb': page('<p onClick={ADD 1 TO WS-N}>{WS-N}</p>') });
check((await run(['check', right])).out.startsWith('OK'), 'and nothing about a right page');
for (const [what, text] of Object.entries({
  'state that starts with a value of the server': state('MOVE 5 TO WS-D\n           ADD 1 TO WS-D\n           MOVE 3 TO WS-C', '<p onClick={ADD 1 TO WS-D; ADD 1 TO WS-C}>{WS-D}{WS-C}</p>'),
  'a paragraph that works state out, also after an event': state('PERFORM NEXT-ONE', '<p onClick={ADD 1 TO WS-N; PERFORM NEXT-ONE}>{WS-D}</p>', '\n       NEXT-ONE.\n           COMPUTE WS-D = WS-N + 1.'),
  'a paragraph for events only, beside state that is computed': state('IF WS-N > 2 MOVE 1 TO WS-D END-IF', '<p onClick={PERFORM ONE-MORE}>{WS-D}</p>', '\n       ONE-MORE.\n           ADD 1 TO WS-N.'),
  'a paragraph for events only': state('CONTINUE', '<p onClick={PERFORM TAKE-IT}>{WS-D}</p>', '\n       TAKE-IT.\n           MOVE WS-N TO WS-D.'),
})) { const r = await run(['check', app('check', { 'src/pages/Index.lyncb': text })]); check(r.code === 0, `takes ${what}`, r.out); }
const later = program('FIRST-ONE', field.replace(' IS STATE', ''), '           GOBACK.') + program('SECOND-ONE', '       01 WS-T               PIC X(9)    VALUE "abc".\n       01 WS-L               BINARY-LONG VALUE 0.', '           COMPUTE WS-L = FUNCTION LENGTH(FUNCTION TRIM(WS-T)) * 2\n           GOBACK.');
const sums = await run(['check', app('check-later', { 'src/pages/Index.lyncb': page('<p>x</p>'), 'src/Later.lyncb': later })]);
check(sums.code === 0, 'only the second program of a file calculates', sums.out);
const kit = (await run(['ui:list'])).out.match(/^ +\w+/gm).map(x => x.trim());
check(kit.length >= 9, 'the kit has components', kit);
for (const name of kit) { const r = await run(['ui:add', name, right]); check(r.code === 0, `ui:add ${name}`, r.out); }
const all = await run(['check', right]);
check(all.code === 0, 'the whole kit compiles', all.out);
check((await run(['ui:add', kit[0], right])).code !== 0, 'ui:add leaves a file that exists alone');
done('Check');
