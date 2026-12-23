// The kanban example: dragging a card, and its buttons, move it to another column, for the next visitor too
import { cpSync, rmSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { check, same, done, serve, chrome, ports } from './lib.mjs';

const PORT = await ports();

const browser = await chrome(PORT + 5);
if (!browser) console.log('  no Chrome on this computer: skipped');
else {
  const dir = mkdtempSync(join(tmpdir(), 'lyncb-drag-'));
  let s;
  try {
    cpSync(fileURLToPath(new URL('../examples/kanban', import.meta.url)), dir, { recursive: true, filter: f => !/[/\\](data|storage|\.lyn-cache)([/\\]|$)|\.sqlite(-wal|-shm)?$/.test(f) });
    s = await serve(dir, PORT, { env: { LYN_JOBS: 'off' } });
    const page = await browser.page();
    const counts = `[...document.querySelectorAll('.kanban-col')].map(c => c.querySelectorAll('.task-card').length).join()`;
    const before = async () => { await page.go(`http://127.0.0.1:${PORT}/`); await page.until(`document.querySelectorAll('.task-card').length === 16`, 'the board'); return page.js(counts); };
    same(await before(), '3,4,3,2,4', 'the board as it starts');
    // each event in its own turn, as in a browser: what follows state is drawn between them
    const drag = `(async () => {
      const turn = () => new Promise(r => setTimeout(r, 30)), dt = new DataTransfer();
      const fire = (el, type) => el.dispatchEvent(new DragEvent(type, { bubbles: true, cancelable: true, dataTransfer: dt }));
      const card = () => document.querySelector('.task-card'), col = () => document.querySelectorAll('.kanban-col')[2];
      fire(card(), 'dragstart'); await turn();
      const carries = dt.types.join(), picked = card().className;
      const allowed = !fire(col(), 'dragover'); await turn();
      const target = col().className;
      fire(col(), 'drop'); fire(card(), 'dragend'); await turn();
      return [carries, picked, allowed, target];
    })()`;
    same(await page.js(drag), ['text/plain', 'task-card dragging', true, 'kanban-col drop-target'], 'the card carries data, and the column takes it');
    await page.until(`${counts} === '2,4,4,2,4'`, 'the card is in the third column');
    check(await page.js(`!document.querySelector('.dragging, .drop-target')`), 'nothing is marked after the drop');
    await page.js(`document.querySelector('.kanban-col:last-child .task-card button:first-child').click()`);
    await page.until(`${counts} === '2,4,4,3,3'`, 'the button moves a card back');
    same(await before(), '2,4,4,3,3', 'the moves are kept');
    same(page.errors, [], 'no errors in the browser');
  } finally { await browser.close(); await s?.stop(); rmSync(dir, { recursive: true, force: true }); }
}
done('Drag and drop');
