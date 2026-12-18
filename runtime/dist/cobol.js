/*! lyn-cobol | MIT | The rules of COBOL and of Lyn's markup, for code made by src/c/lyn_js.c.
 * src/c/lyn_eval.c does the same for markup on the server: change both. */
(function (g) {
  "use strict";
  var own = Object.prototype.hasOwnProperty;
  function php() { return g.__pe && g.__pe.php; }
  function isObj(v) { return v !== null && typeof v === "object"; }
  function nul(v) { return v === undefined || v === null; }

  /* ---- values ---- */
  function t(v) { /* as a condition */
    if (nul(v) || v === false || v === 0) return false;
    if (typeof v === "string") return v !== "0" && /[^ ]/.test(v);
    if (Array.isArray(v)) return v.length > 0;
    if (isObj(v)) return keys(v).length > 0;
    return true;
  }
  function json(v) { var p = php(); return p && p.json ? p.json(v) : JSON.stringify(v); }
  function s(v) { /* as text */
    if (typeof v === "string") return v;
    if (nul(v) || v === false) return "";
    if (v === true) return "1";
    if (typeof v === "number") {
      if (!isFinite(v)) return "0";
      return Number.isSafeInteger(v) ? String(v + 0) : String(Number(v.toPrecision(14)));
    }
    return isObj(v) ? json(v) : String(v);
  }
  function x(v) { /* between tags */
    if (nul(v) || typeof v === "boolean") return "";
    if (Array.isArray(v)) return v.map(x).join("");
    if (typeof v === "number" && Number.isSafeInteger(v)) return v + 0;
    return s(v);
  }
  function a(v) { return nul(v) || v === false ? null : v === true ? true : s(v); } /* in an attribute */
  var NUM = /^[ \t\n\r\v\f]*([+-]?(?:\d+(?:\.\d*)?|\.\d+))/;
  function nv(v) { /* as a number */
    if (typeof v === "number") return isFinite(v) ? v : 0;
    if (v === true) return 1;
    if (typeof v !== "string") return 0;
    var m = NUM.exec(v);
    return m ? Number(m[1]) : 0;
  }
  function numeric(v) { return /^[ \t\n\r\v\f]*[+-]?(\d+(\.\d*)?|\.\d+)[ \t\n\r\v\f]*$/.test(v); }
  function rtrim(v) { return v.replace(/ +$/, ""); }
  function chars(v) { return Array.from(v); }
  function bytes(ch) { var c = ch.codePointAt(0); return c < 128 ? 1 : c < 2048 ? 2 : c < 65536 ? 3 : 4; }
  function size(v) { var n = 0; for (var ch of v) n += bytes(ch); return n; }

  /* ---- comparing in markup ---- */
  function order(p, q) { /* by code point, which is the order of the bytes on the server */
    var l = chars(p), r = chars(q);
    for (var i = 0; i < l.length && i < r.length; i++) if (l[i] !== r[i]) return l[i].codePointAt(0) < r[i].codePointAt(0) ? -1 : 1;
    return l.length - r.length;
  }
  function eq(p, q) {
    if (nul(p)) p = null;
    if (nul(q)) q = null;
    if (p === q) return true;
    if (typeof p === "boolean" || typeof q === "boolean") return t(p) === t(q);
    if (p === null) return typeof q === "string" && rtrim(q) === "";
    if (q === null) return typeof p === "string" && rtrim(p) === "";
    if (isObj(p) || isObj(q)) return isObj(p) && isObj(q) && json(p) === json(q);
    if (typeof p === "string" && typeof q === "string") return rtrim(p) === rtrim(q);
    if (typeof p === "number" && typeof q === "number") return p === q;
    var n = typeof p === "number" ? p : q, w = typeof p === "number" ? q : p;
    return numeric(w) ? n === nv(w) : s(n) === rtrim(w);
  }
  function cmp(p, q) {
    if (isObj(p) || isObj(q)) return 0;
    var ps = typeof p === "string", qs = typeof q === "string";
    if ((ps && (qs || nul(q))) || (qs && nul(p))) return order(rtrim(s(p)), rtrim(s(q)));
    if ((ps && !numeric(p)) || (qs && !numeric(q))) return order(rtrim(s(p)), rtrim(s(q)));
    return nv(p) - nv(q);
  }

  /* ---- parts ---- */
  function get(o, k) {
    if (k === "length") {
      if (typeof o === "string") return chars(o).length;
      if (Array.isArray(o)) return o.length;
    }
    return isObj(o) && !Array.isArray(o) && own.call(o, k) ? o[k] : null;
  }
  function at(o, k) {
    if (Array.isArray(o) || typeof o === "string") {
      var i = typeof k === "number" ? k : typeof k === "string" && /^\d+$/.test(k) ? Number(k) : -1, l = typeof o === "string" ? chars(o) : o;
      return Number.isInteger(i) && i >= 0 && i < l.length ? l[i] : null;
    }
    return get(o, s(k)) === null && s(k) === "length" && isObj(o) && own.call(o, "length") ? o.length : get(o, s(k));
  }
  function list(o) { return Array.isArray(o) ? o : []; }
  function keys(o) {
    if (Array.isArray(o)) return o.map(function (_, i) { return i; });
    return isObj(o) ? (php() && php().ownKeys ? php().ownKeys(o) : Object.keys(o)) : [];
  }
  function cut(l, from, to) {
    var n = l.length, b = Math.trunc(nv(from)), e = nul(to) ? n : Math.trunc(nv(to));
    b = b < 0 ? Math.max(0, n + b) : Math.min(b, n);
    e = e < 0 ? Math.max(0, n + e) : Math.min(e, n);
    return l.slice(b, Math.max(b, e));
  }

  /* ---- decimals ---- */
  function fix(v, n) { /* n decimals, a half goes away from zero */
    v = nv(v);
    n = Math.min(9, Math.max(0, Math.trunc(nv(n))));
    var d = String(Math.floor(Number((Math.abs(v) * Math.pow(10, n)).toPrecision(15)) + 0.5));
    if (d.indexOf("e") >= 0) return s(v);
    while (d.length <= n) d = "0" + d;
    var r = n ? d.slice(0, -n) + "." + d.slice(-n) : d;
    return v < 0 && /[1-9]/.test(r) ? "-" + r : r;
  }
  function commas(r) { return r.replace(/^(-?\d+)/, function (d) { return d.replace(/\B(?=(\d{3})+$)/g, ","); }); }

  /* ---- fields ---- */
  function scaled(v, dec, rounded) {
    var n = Number((Math.abs(v) * Math.pow(10, dec)).toPrecision(15));
    return Math.floor(rounded ? n + 0.5 : n);
  }
  function num(v, digits, dec, signed, rounded, old) { /* PIC 9: digits that don't fit fall off in front */
    if (!isFinite(v)) return old || 0;
    var n = (scaled(v, dec, rounded) % Math.pow(10, digits)) / Math.pow(10, dec);
    return signed && v < 0 && n ? -n : n;
  }
  function whole(v, rounded, old) { return !isFinite(v) ? old || 0 : (v < 0 ? -1 : 1) * scaled(v, 0, rounded); }
  function str(v, width) { /* PIC X: cut off at its length, without the spaces at the end */
    if (v.length * 4 > width && size(v) > width) {
      var n = 0, r = "";
      for (var ch of v) { n += bytes(ch); if (n > width) break; r += ch; }
      v = r;
    }
    return rtrim(v);
  }
  function pad(v, width) { var n = width - size(v); return n > 0 ? v + " ".repeat(n) : v; }
  function dg(v, digits, dec) { var d = String(scaled(v, dec, false)); while (d.length < digits) d = "0" + d; return d.slice(-digits); }

  function ed(v, pic) { /* edited numbers: Z(5)9.99, $$,$$9.99, ---9, ***9, 99/99, 9-, CR */
    var dot = pic.indexOf("."), tail = /(CR|DB)$/.exec(pic), body = tail ? pic.slice(0, -2) : pic, i, ch;
    if (!isFinite(v)) v = 0;
    var front = { "+": 0, "-": 0, "$": 0 };
    for (i = 0; i < body.length; i++) if (body[i] in front) front[body[i]]++;
    var dec = 0, whole_ = 0, seen = false, floats = front["$"] > 1 ? "$" : front["+"] > 1 ? "+" : front["-"] > 1 ? "-" : "";
    for (i = 0; i < body.length; i++) {
      ch = body[i];
      if (i === dot) { seen = true; continue; }
      if (ch === "9" || ch === "Z" || ch === "*" || ch === floats) { if (seen) dec++; else whole_++; }
    }
    if (floats) whole_--; /* the first one is only a place for the sign */
    var all = dg(Math.abs(v), whole_ + dec, dec), neg = v < 0 && /[1-9]/.test(all), p = 0, on = false, out = [], place = -1, sup = /\*/.test(body) ? "*" : " ", first = true;
    function sign(c) { return c === "$" ? "$" : neg ? "-" : c === "+" ? "+" : " "; }
    for (i = 0; i < body.length; i++) {
      ch = body[i];
      if (ch === floats && first) { first = false; out.push(" "); place = out.length - 1; continue; }
      if (ch === "9") { on = true; out.push(all[p++]); }
      else if (ch === "Z" || ch === "*" || ch === floats) {
        var d = all[p++];
        if (d !== "0") on = true;
        if (i > dot && dot >= 0 && /9/.test(body) === false && /[1-9]/.test(all)) on = true;
        if (on) out.push(d); else { out.push(sup); if (ch === floats) place = out.length - 1; }
      } else if (ch === ".") { if (/9/.test(body) || /[1-9]/.test(all)) { on = true; out.push("."); } else out.push(sup === "*" ? "." : " "); }
      else if (ch === ",") { if (on) out.push(","); else { out.push(sup); if (floats) place = out.length - 1; } }
      else if (ch === "B") out.push(" ");
      else if (ch === "0" || ch === "/") out.push(on || /^[^Z*$+-]*$/.test(body.slice(0, i)) ? ch : sup);
      else if (ch === "+" || ch === "-" || ch === "$") out.push(sign(ch));
    }
    if (floats && place >= 0 && (on || /9/.test(body))) out[place] = sign(floats);
    if (!/9/.test(body) && !/[1-9]/.test(all) && sup !== "*") return "";
    return rtrim(out.join("") + (tail ? (neg ? tail[1] : "  ") : ""));
  }

  /* ---- text in markup; on the server the same letters have capitals ---- */
  function upper(v) { return s(v).replace(/[a-z\u00e0-\u00f6\u00f8-\u00fe]/g, function (c) { return c.toUpperCase(); }); }
  function lower(v) { return s(v).replace(/[A-Z\u00c0-\u00d6\u00d8-\u00de]/g, function (c) { return c.toLowerCase(); }); }

  g.__cob = {
    t: t, s: s, x: x, a: a, nv: nv, get: get, at: at, eq: eq, num: num, str: str, pad: pad, dg: dg, ed: ed, len: size,
    ne: function (p, q) { return !eq(p, q); },
    lt: function (p, q) { return cmp(p, q) < 0; },
    le: function (p, q) { return cmp(p, q) <= 0; },
    gt: function (p, q) { return cmp(p, q) > 0; },
    ge: function (p, q) { return cmp(p, q) >= 0; },
    add: function (p, q) { return typeof p === "string" || typeof q === "string" ? s(p) + s(q) : nv(p) + nv(q); },
    sub: function (p, q) { return nv(p) - nv(q); },
    mul: function (p, q) { return nv(p) * nv(q); },
    div: function (p, q) { return nv(q) ? nv(p) / nv(q) : 0; },
    rem: function (p, q) { return nv(q) ? (nv(p) % nv(q)) + 0 : 0; },
    mod: function (p, q) { return q ? p - q * Math.floor(p / q) : 0; },
    pow: function (p, q) { var r = Math.pow(nv(p), nv(q)); return isFinite(r) ? r : 0; },
    neg: function (p) { return 0 - nv(p); },
    cat: function (p, q) { return s(p) + s(q); },
    and: function (p, f) { return t(p) ? f() : p; },
    or: function (p, f) { return t(p) ? p : f(); },
    nn: function (p, f) { return nul(p) ? f() : p; },
    uri: function (v) { return encodeURIComponent(s(v)); },
    isnum: function (v, width) { v = typeof v === "number" ? "0" : s(v); return /^\d+$/.test(width ? pad(v, width) : v); },

    map: function (l, f) { return list(l).map(function (v, i) { return f(v, i); }); },
    filter: function (l, f) { return list(l).filter(function (v, i) { return t(f(v, i)); }); },
    find: function (l, f) { l = list(l); for (var i = 0; i < l.length; i++) if (t(f(l[i], i))) return l[i]; return null; },
    some: function (l, f) { return list(l).some(function (v, i) { return t(f(v, i)); }); },
    every: function (l, f) { return list(l).every(function (v, i) { return t(f(v, i)); }); },
    reduce: function (l, f, from) { return list(l).reduce(function (p, v) { return f(p, v); }, from); },
    sort: function (l, f) { return list(l).slice().sort(f ? function (p, q) { return nv(f(p, q)); } : function (p, q) { return order(s(p), s(q)); }); },
    join: function (l, sep) { return list(l).map(s).join(sep === undefined ? "," : s(sep)); },
    includes: function (l, v) { return typeof l === "string" ? l.indexOf(s(v)) >= 0 : list(l).some(function (w) { return eq(w, v); }); },
    slice: function (l, from, to) { return typeof l === "string" ? cut(chars(l), from, to).join("") : cut(list(l), from, to); },
    reverse: function (l) { return list(l).slice().reverse(); },
    toUpperCase: upper, toLowerCase: lower,
    trim: function (v) { return s(v).replace(/^[ \t\n\r\v\f]+|[ \t\n\r\v\f]+$/g, ""); },
    startsWith: function (v, p) { return s(v).indexOf(s(p)) === 0; },
    endsWith: function (v, p) { v = s(v); p = s(p); return v.length >= p.length && v.slice(v.length - p.length) === p; },
    split: function (v, sep) { return s(sep) === "" ? [s(v)] : s(v).split(s(sep)); },
    toFixed: fix, fixed: function (v, n) { return fix(v, n === undefined ? 2 : n); },
    money: function (v, sign) { return (sign === undefined ? "$" : s(sign)) + commas(fix(v, 2)); },
    cents: function (n) { return commas(fix(n / 100, 2)); },
    round: function (v, n) { return Number(fix(v, n === undefined ? 0 : n)); },
    floor: function (v) { return Math.floor(nv(v)) + 0; },
    ceil: function (v) { return Math.ceil(nv(v)) + 0; },
    abs: function (v) { return Math.abs(nv(v)); },
    min: function (p, q) { return Math.min(nv(p), nv(q)); },
    max: function (p, q) { return Math.max(nv(p), nv(q)); },
    keys: keys,
    values: function (o) { return Array.isArray(o) ? o : keys(o).map(function (k) { return o[k]; }); },

    /* statements */
    i32: function (v, rounded, old) { return whole(v, rounded, old) | 0; },
    i64: function (v, rounded, old) { return whole(v, rounded, old) + 0; },
    dv: function (p, q) { return q ? p / q : NaN; }, /* dividing by zero leaves the field as it was */
    q: function (p, q) { return Number(p.toPrecision(14)) - Number(q.toPrecision(14)); },
    cs: function (p, q) { /* text of different length: as if the short one went on with spaces */
      var n = Math.max(p.length, q.length);
      return order(p.length < n ? p + " ".repeat(n - p.length) : p, q.length < n ? q + " ".repeat(n - q.length) : q);
    },
    cz: function (v) { return /^0+$/.test(v) ? 0 : order(v, "0".repeat(v.length || 1)); },
    tr: function (v, side) { if (side !== "l") v = rtrim(v); return side === "r" ? v : v.replace(/^ +/, ""); },
    up: function (v) { return v.replace(/[a-z]/g, function (c) { return c.toUpperCase(); }); },
    lo: function (v) { return v.replace(/[A-Z]/g, function (c) { return c.toLowerCase(); }); },
    rv: function (v) { return chars(v).reverse().join(""); },
    upto: function (v, mark) { var i = v.indexOf(mark === "" ? " " : mark); return i < 0 ? v : v.slice(0, i); },
    stg: function (old, text, width) { /* STRING leaves what stands behind the new text */
      var n = size(text), rest = "", m = 0;
      for (var ch of pad(old, width)) { m += bytes(ch); if (m > n) rest += ch; }
      return str(text + rest, width);
    },
    json: function (v) { if (typeof v !== "string") return v; try { return php() && php().parseJson ? php().parseJson(v) : JSON.parse(v); } catch (e) { return v; } },
    copy: function (v) { return isObj(v) ? (php() && php().copy ? php().copy(v) : JSON.parse(JSON.stringify(v))) : v; },
    key: s,
    put: function (o, path, v) {
      if (!isObj(o)) o = {};
      if (php() && php().put) return php().put(o, path, v);
      var p = o;
      for (var i = 0; i < path.length - 1; i++) p = p[path[i]] = isObj(p[path[i]]) ? p[path[i]] : {};
      p[path[path.length - 1]] = v;
      return o;
    },
    loop: function (n) { if (n > 1000000) throw new Error("This PERFORM UNTIL went round a million times: its condition never comes true"); },

    /* events */
    ev: function (e) { var el = e && (e.target || e); return el && el.value !== undefined && el.value !== null ? String(el.value) : ""; },
    ec: function (e) { var el = e && (e.target || e); return !!(el && el.checked); },
    ek: function (e) { return e && e.key ? String(e.key) : ""; },
    arg: function (v, type) {
      if (type === "int") return Math.trunc(nv(v)) + 0;
      if (type === "float") return nv(v);
      if (type === "bool") return t(v);
      if (type === "string") return s(v);
      if (type === "array") return Array.isArray(v) ? this.copy(v) : [];
      return type === "object" && !isObj(v) ? {} : this.copy(v);
    },
    call: async function (fn, args, handled) {
      if (!handled) return { ok: true, val: await g.__lyn.callServer(fn, args) };
      try { return { ok: true, val: await g.__lyn.callServer(fn, args) }; }
      catch (e) { return { ok: false, val: null, err: e && e.message ? String(e.message) : "The server could not be reached" }; }
    }
  };
})(typeof window !== "undefined" ? window : globalThis);
