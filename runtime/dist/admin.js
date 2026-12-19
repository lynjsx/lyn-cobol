// The Admin Console: shows what an @Admin program answers. Everything from the app goes in as text, never as markup.
(function () {
  'use strict';
  const el = (name, text, ...children) => { const e = document.createElement(name); if (text != null) e.textContent = text; e.append(...children); return e; };
  const show = v => v == null ? '' : typeof v === 'object' ? JSON.stringify(v) : String(v);
  const list = v => Array.isArray(v) ? v : v == null ? [] : [v];
  const row = v => v && typeof v === 'object' && !Array.isArray(v) ? v : { value: v };
  // [{label, value}] as it is, {"members": 7} and [{"members": 7}] as label and value
  const pairs = v => list(v).flatMap(r => { const o = row(r); return 'label' in o && 'value' in o ? [[o.label, o.value]] : Object.entries(o); });
  const tile = (label, value) => { const d = el('div', null, el('div', label), el('strong', show(value))); d.className = 'card'; return d; };
  const grid = items => { const d = el('div', null, ...items); d.className = 'grid'; return d; };
  const table = rows => {
    const names = [...new Set(rows.flatMap(r => Object.keys(row(r))))];
    return el('table', null, el('thead', null, el('tr', null, ...names.map(n => el('th', n)))),
      el('tbody', null, ...rows.map(r => el('tr', null, ...names.map(n => el('td', show(row(r)[n])))))));
  };
  const RENDER = {
    table: v => table(list(v)),
    stats: v => grid(pairs(v).map(([k, x]) => tile(k, x))),
    kv: v => el('table', null, ...pairs(v).map(([k, x]) => el('tr', null, el('th', k), el('td', show(x))))),
    cards: v => grid(list(v).map(r => { const d = el('div', null, RENDER.kv(row(r))); d.className = 'card'; return d; })),
    timeline: v => el('ol', null, ...list(v).map(r => el('li', Object.values(row(r)).map(show).join(' · ')))),
    chart: v => {
      const p = pairs(v).filter(([, x]) => x !== '' && Number.isFinite(Number(x))), most = Math.max(1, ...p.map(([, x]) => Math.abs(Number(x))));
      return el('table', null, ...p.map(([k, x]) => { const bar = el('div'); bar.className = 'bar'; bar.style.width = `${Math.abs(Number(x)) / most * 100}%`; return el('tr', null, el('th', k), el('td', show(x)), el('td', null, bar)); }));
    },
    json: v => el('pre', JSON.stringify(v, null, 2)),
    markdown: v => el('pre', typeof v === 'string' ? v : show(v)),
    // A page of its own, without scripts and without this site's cookies
    html: v => { const f = el('iframe'); f.setAttribute('sandbox', ''); f.srcdoc = show(v); return f; },
  };
  const post = (what, body) => fetch(`/_lyn/admin/api/${what}`, { method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Lyn-Admin': '1' }, body: JSON.stringify(body) });
  document.addEventListener('submit', async e => {
    if (e.target.id !== 'signin') return;
    e.preventDefault();
    const f = e.target, b = f.querySelector('button'), why = f.querySelector('#why');
    b.disabled = true; why.textContent = '';
    try {
      const a = await (await post('login', { username: f.username.value, password: f.password.value })).json();
      if (a.ok) return location.reload();
      why.textContent = a.error;
    } catch { why.textContent = 'No answer from the server'; }
    b.disabled = false;
  });
  document.addEventListener('click', async e => {
    if (e.target.id === 'signout') { await post('logout', {}); location.reload(); return; }
    const b = e.target.closest('button[data-view]');
    if (!b) return;
    const out = b.closest('section').querySelector('.out');
    b.disabled = true;
    try {
      const r = await post('call', { fn: b.dataset.view, args: [] });
      const a = await r.json();
      if (!a.ok) throw new Error(a.error || `HTTP ${r.status}`);
      const how = RENDER[b.dataset.renderer] || (Array.isArray(a.result) ? RENDER.table : RENDER.kv);
      out.replaceChildren(Array.isArray(a.result) && !a.result.length ? el('p', 'Nothing here') : how(a.result));
    } catch (x) { out.replaceChildren(el('p', x.message)); }
    b.disabled = false;
  });
})();
