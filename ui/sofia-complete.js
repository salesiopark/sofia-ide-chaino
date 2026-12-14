// Completion, parameter hints and hover for Sofia in the editor (Monaco): the standard library and the pixel module.
//
// The lists:
//   stdlib-api.json     the basic functions, str/list/dict/math (pre-declared), os/json/bit/file (imported):
//                       the VM's names with the docs' parameters (core/stdapi.js, tools/make-stdlib.js)
//   pixel               pixel --hostlist with the spec's names (core/pixelapi.js), from main.js
// together: { modules: { math: { functions, constants, classes, preloaded | importable, prefix }, … },
//             colon: { str: {…}, list: {…}, dict: {…} }, basic: {…}, globals: {…} }
//
// What it knows of a file it reads from the text alone, with no run:
//   import json / import json as j / import pixel (Rect, Circle as C)        the modules and names of this file
//   class Ship(px.Image) … end                                                a class of the file on a host class
//   let hero = px.Sprite(sheet), self.box = px.Rect(4, 4), let s = 'a'       a name made from something known
//   px.Rect(4, 4).setXY(1, 2).   s:trim():split(',')                         chains, by what each call gives
// pixel's methods give the object itself (checked on the host, 2026-12-06) except get…, is…, hits…, remove and
// globalToLocal, and addTimer gives a Timer. A `:` call gives what its doc row says (`→ 리스트`). After a `:` whose
// value is not known, the functions of str, list and dict are all offered, each marked with its kind.
(function (root) {
  'use strict';

  const ID = /[A-Za-z_]\w*/y;
  const COLON_TITLE = { str: 's', list: 'l', dict: 'd' };
  const KIND_WORD = { str: '문자열', list: '리스트', dict: '딕셔너리', num: '숫자', bool: '불리언' };

  // ---------------------------------------------------------------- the text

  // A line with its strings and comment blanked out (the same length; the quotes stay), so brackets, dots and
  // colons in them do not count. { text, open }: open is 'string' or 'comment' when the line ends inside one.
  function scanLine(line) {
    let out = '';
    let quote = null;
    for (let k = 0; k < line.length; k++) {
      const ch = line[k];
      if (quote) {
        if (ch === '\\') {
          out += k + 1 < line.length ? '  ' : ' ';
          k++;
          continue;
        }
        if (ch === quote) {
          quote = null;
          out += ch;
        } else {
          out += ' ';
        }
      } else if (ch === '-' && line[k + 1] === '-') {
        return { text: out + ' '.repeat(line.length - k), open: 'comment' };
      } else {
        if (ch === "'" || ch === '"') {
          quote = ch;
        }
        out += ch;
      }
    }
    return { text: out, open: quote ? 'string' : null };
  }
  const maskLine = (line) => scanLine(line).text;

  // The chain that ends at the end of `text`: `px.Rect(4, 4).setXY(1, 2)` of `let r = px.Rect(4, 4).setXY(1, 2)`
  function chainBefore(text) {
    let k = text.length;
    for (;;) {
      const c = text[k - 1];
      if (c === "'" || c === '"') {                // a string starts the chain: `'a,b':split(',')`
        const j = text.lastIndexOf(c, k - 2);
        return j < 0 ? null : text.slice(j);
      }
      if (c === '}') {                             // a list or a dict starts it: `{1, 2}:join()`
        let depth = 0;
        for (let j = k - 1; j >= 0; j--) {
          if (text[j] === '}' || text[j] === ')' || text[j] === ']') {
            depth++;
          } else if (text[j] === '{' || text[j] === '(' || text[j] === '[') {
            depth--;
            if (depth === 0) {
              return text.slice(j);
            }
          }
        }
        return null;
      }
      if (c === ')' || c === ']') {                // a call or an index: back to its opening bracket
        let depth = 0;
        let j = k - 1;
        for (; j >= 0; j--) {
          const d = text[j];
          if (d === ')' || d === ']' || d === '}') {
            depth++;
          } else if (d === '(' || d === '[' || d === '{') {
            depth--;
            if (depth === 0) {
              break;
            }
          }
        }
        if (j < 0) {
          return null;
        }
        k = j;
        continue;
      }
      let j = k;
      while (j > 0 && /\w/.test(text[j - 1])) {
        j--;
      }
      if (j === k) {
        return null;                               // `(a + b).x`, `'s':x`: not a chain of names
      }
      k = j;
      if (k > 0 && (text[k - 1] === '.' || text[k - 1] === ':')) {
        k--;
        continue;
      }
      return text.slice(k);
    }
  }

  // 'px.Rect(4, 4).setXY(1, 2)' -> [{ id: 'px' }, { dot: 'Rect' }, { call: true }, { dot: 'setXY' }, { call: true }]
  // (`s:trim()` gives { colon: 'trim' })
  function parseChain(text) {
    const steps = [];
    let k;
    if (text && (text[0] === "'" || text[0] === '"' || text[0] === '{')) {
      const kind = literalKind(text);
      if (!kind) {
        return null;
      }
      k = text[0] === '{' ? closing(text, 0) + 1 : text.indexOf(text[0], 1) + 1;
      if (k <= 0) {
        return null;
      }
      steps.push({ lit: kind });
    } else {
      ID.lastIndex = 0;
      const first = ID.exec(text || '');
      if (!first) {
        return null;
      }
      steps.push({ id: first[0] });
      k = first[0].length;
    }
    while (k < text.length) {
      while (k < text.length && text[k] === ' ') {
        k++;
      }
      const ch = text[k];
      if (ch === '.' || ch === ':') {
        k++;
        ID.lastIndex = k;
        const m = ID.exec(text);
        if (!m) {
          return steps;
        }
        steps.push(ch === '.' ? { dot: m[0] } : { colon: m[0] });
        k += m[0].length;
      } else if (ch === '(' || ch === '[') {
        const close = ch === '(' ? ')' : ']';
        let depth = 0;
        let j = k;
        for (; j < text.length; j++) {
          if (text[j] === '(' || text[j] === '[' || text[j] === '{') {
            depth++;
          } else if (text[j] === ')' || text[j] === ']' || text[j] === '}') {
            depth--;
            if (depth === 0) {
              break;
            }
          }
        }
        if (j >= text.length || text[j] !== close) {
          return steps;                            // still open: the chain ends here
        }
        steps.push(ch === '(' ? { call: true } : { index: true });
        k = j + 1;
      } else {
        break;
      }
    }
    return steps;
  }

  // Where the bracket at `at` closes (-1 when it does not)
  function closing(text, at) {
    let depth = 0;
    for (let k = at; k < text.length; k++) {
      const c = text[k];
      if (c === '{' || c === '(' || c === '[') {
        depth++;
      } else if (c === '}' || c === ')' || c === ']') {
        depth--;
        if (depth === 0) {
          return k;
        }
      }
    }
    return -1;
  }

  // The kind of a literal at the start of (masked) text: 'str', 'num', 'bool', 'list', 'dict' or null
  function literalKind(text) {
    const t = text.trim();
    if (/^['"]/.test(t)) {
      return 'str';
    }
    if (/^-?\d/.test(t)) {
      return 'num';
    }
    if (/^(true|false)\b/.test(t)) {
      return 'bool';
    }
    if (t[0] !== '{') {
      return null;
    }
    let depth = 0;
    for (let k = 0; k < t.length; k++) {
      const c = t[k];
      if (c === '{' || c === '(' || c === '[') {
        depth++;
      } else if (c === '}' || c === ')' || c === ']') {
        depth--;
        if (depth === 0) {
          return 'list';
        }
      } else if (depth === 1 && c === '=' && t[k + 1] !== '=' && !/[=<>~!]/.test(t[k - 1])) {
        return 'dict';                             // `{=}`, `{x = 1}`
      }
    }
    return null;
  }

  // ---------------------------------------------------------------- the file

  // What the file says: { aliases: { px: 'pixel' }, direct: { R: { module, name } }, classes, assigns, classAt }
  function analyze(text) {
    const lines = text.split(/\r?\n/).map(maskLine);
    const joined = lines.join('\n');
    const info = { aliases: {}, direct: {}, classes: {}, spans: [], assigns: [] };
    let m;
    const asRe = /^\s*import\s+([A-Za-z_][\w.]*)(?:\s+as\s+([A-Za-z_]\w*))?\s*$/gm;
    while ((m = asRe.exec(joined))) {
      info.aliases[m[2] || m[1]] = m[1];
    }
    const listRe = /^\s*import\s+([A-Za-z_][\w.]*)\s*\(([^)]*)\)/gm;
    while ((m = listRe.exec(joined))) {
      for (const part of m[2].split(',')) {
        const p = /^\s*([A-Za-z_]\w*)(?:\s+as\s+([A-Za-z_]\w*))?\s*$/.exec(part);
        if (p) {
          info.direct[p[2] || p[1]] = { module: m[1], name: p[1] };
        }
      }
    }
    // the classes of the file: their base, methods and fields, and the lines they span
    for (let i = 0; i < lines.length; i++) {
      const c = /^(\s*)class\s+([A-Za-z_]\w*)\s*(?:\(\s*([A-Za-z_][\w.]*)\s*\))?/.exec(lines[i]);
      if (!c) {
        continue;
      }
      const indent = c[1].length;
      const cls = { base: c[3] || null, methods: {}, fields: {}, from: i, to: lines.length - 1 };
      for (let j = i + 1; j < lines.length; j++) {
        const l = lines[j];
        const ind = /^\s*/.exec(l)[0].length;
        if (/^\s*end\b/.test(l) && ind === indent) {
          cls.to = j;
          break;
        }
        if (l.trim() && ind <= indent && !/^\s*end\b/.test(l)) {
          cls.to = j - 1;
          break;
        }
        const f = /^\s*func\s+([A-Za-z_]\w*)\s*\(([^)]*)\)/.exec(l);
        if (f) {
          cls.methods[f[1]] = f[2].split(',').map((s) => s.trim()).filter(Boolean);
        }
      }
      info.classes[c[2]] = cls;
      info.spans.push([cls.from, cls.to, c[2]]);
    }
    info.classAt = (line) => {
      let best = null;
      for (const [a, b, name] of info.spans) {
        if (line >= a && line <= b && (!best || a >= best[0])) {
          best = [a, b, name];
        }
      }
      return best ? best[2] : null;
    };
    // the names made from something known: `let a = …`, `a = …`, `self.a = …`
    for (let i = 0; i < lines.length; i++) {
      const l = lines[i];
      const a = /^\s*(?:(?:let|const)\s+)?((?:self\.)?[A-Za-z_]\w*)\s*=(?!=)\s*(.+)$/.exec(l);
      if (a && !/^\s*(if|while|for|return|elseif)\b/.test(l)) {
        info.assigns.push({ line: i, name: a[1], rhs: a[2].trim() });
      }
      if (/^\s*self\.[A-Za-z_]\w*\s*=(?!=)/.test(l)) {
        const cname = info.classAt(i);
        const f = /^\s*self\.([A-Za-z_]\w*)/.exec(l)[1];
        if (cname && info.classes[cname]) {
          info.classes[cname].fields[f] = true;
        }
      }
    }
    info.words = () => {
      if (!info._words) {
        info._words = new Set(joined.match(/[A-Za-z_]\w*/g) || []);
      }
      return info._words;
    };
    return info;
  }

  // ---------------------------------------------------------------- what a chain is

  // The module a name stands for in this file: an import (`import json as j`) or a pre-declared one (`math`)
  function moduleOf(api, info, id) {
    if (info.aliases[id] !== undefined) {
      return api.modules[info.aliases[id]] ? info.aliases[id] : null;
    }
    return api.modules[id] && api.modules[id].preloaded ? id : null;
  }

  // The host class under a class of the file (through its bases): { module, name } or null
  function hostBaseOf(api, info, name, seen = new Set()) {
    const c = info.classes[name];
    if (!c || !c.base || seen.has(name)) {
      return null;
    }
    seen.add(name);
    const b = c.base.split('.');
    if (b.length === 2) {
      const mod = moduleOf(api, info, b[0]);
      return mod && api.modules[mod].classes[b[1]] ? { module: mod, name: b[1] } : null;
    }
    const d = info.direct[b[0]];
    if (d && api.modules[d.module] && api.modules[d.module].classes[d.name]) {
      return { module: d.module, name: d.name };
    }
    if (api.classes && api.classes[b[0]]) {
      return { module: null, name: b[0] };
    }
    return hostBaseOf(api, info, b[0], seen);
  }

  function returnsOf(name) {
    if (name === 'addTimer') {
      return 'Timer';
    }
    if (/^(get|is|hits|read|tempC|who|ping)/.test(name) || name === 'remove' || name === 'globalToLocal' || name === 'close') {
      return null;
    }
    return 'self';
  }

  const classOf = (api, t) => (!t ? null
    : t.module ? (api.modules[t.module] ? api.modules[t.module].classes[t.name] : null)
    : (api.classes ? api.classes[t.name] : null));

  // The value of a chain, as far as it is known:
  //   { kind: 'module', module }              a module (px, math, j)
  //   { kind: 'hostclass', module, name }     a host class itself (px.Circle)
  //   { kind: 'userclass', name }             a class of the file
  //   { kind: 'obj', module, name, user }     an object of a host class (user: the file's class it was made of)
  //   { kind: 'value', type }                 a string, list, dict, number or bool
  //   { kind: 'fn', module, name }            a module function (math.floor) or a basic one (module null: print)
  //   { kind: 'colonfn', type, name }         a `:` function (s:split)
  //   { kind: 'method', name, owner, of }     a host method of an object, `of` the object
  //   { kind: 'super', name }                 `super` in a class of the file
  function evalSteps(api, info, steps, line, depth = 0) {
    if (!steps || !steps.length || depth > 8) {
      return null;
    }
    let t = null;
    const id = steps[0].id;
    const cname = info.classAt(line);
    const mod = id && moduleOf(api, info, id);
    if (steps[0].lit) {
      t = { kind: 'value', type: steps[0].lit };
    } else if (mod) {
      t = { kind: 'module', module: mod };
    } else if (id === 'self' && cname) {
      const b = hostBaseOf(api, info, cname);
      t = { kind: 'obj', module: b && b.module, name: b && b.name, user: cname };
    } else if (id === 'super' && cname) {
      t = { kind: 'super', name: cname };
    } else if (info.direct[id]) {
      const d = info.direct[id];
      const m = api.modules[d.module];
      t = !m ? null : m.classes[d.name] ? { kind: 'hostclass', module: d.module, name: d.name }
        : m.functions[d.name] ? { kind: 'fn', module: d.module, name: d.name } : null;
    } else if (info.classes[id]) {
      t = { kind: 'userclass', name: id };
    } else if (api.classes && api.classes[id]) {
      t = { kind: 'hostclass', module: null, name: id };
    } else if (api.basic[id]) {
      t = { kind: 'fn', module: null, name: id };
    } else if (api.globals[id]) {
      t = { kind: 'value', type: api.globals[id].type };
    } else {
      t = typeOfName(api, info, id, line, depth);
    }
    for (let k = 1; k < steps.length && t; k++) {
      const s = steps[k];
      if (s.dot !== undefined) {
        t = member(api, info, t, s.dot, line, depth);
      } else if (s.colon !== undefined) {
        t = t.kind === 'value' && api.colon[t.type] && api.colon[t.type][s.colon] ? { kind: 'colonfn', type: t.type, name: s.colon } : null;
      } else if (s.call) {
        if (t.kind === 'hostclass') {
          t = { kind: 'obj', module: t.module, name: t.name };
        } else if (t.kind === 'userclass') {
          const b = hostBaseOf(api, info, t.name);
          t = { kind: 'obj', module: b && b.module, name: b && b.name, user: t.name };
        } else if (t.kind === 'method') {
          const f = fnData(api, t);
          if (f && typeof f.returns === 'string' && f.returns.includes('.')) {
            const dot = f.returns.indexOf('.');
            const rMod = f.returns.slice(0, dot);
            const rCls = f.returns.slice(dot + 1);
            if (api.modules[rMod] && api.modules[rMod].classes && api.modules[rMod].classes[rCls]) {
              t = { kind: 'obj', module: rMod, name: rCls };
              continue;
            }
          }
          if (f && typeof f.returns === 'string' && api.classes && api.classes[f.returns]) {
            t = { kind: 'obj', module: null, name: f.returns };
            continue;
          }
          const r = returnsOf(t.name);
          t = r === 'self' ? t.of : r ? { kind: 'obj', module: t.of.module, name: r } : null;
        } else if (t.kind === 'fn' || t.kind === 'colonfn') {
          const f = fnData(api, t);
          t = f && f.returns ? { kind: 'value', type: f.returns } : null;
        } else {
          t = null;
        }
      } else {
        t = t.kind === 'value' && t.type === 'str' ? t : null;   // s[i] is a string; a list's item is not known
      }
    }
    return t;
  }

  function member(api, info, t, name, line, depth) {
    if (t.kind === 'module') {
      const m = api.modules[t.module];
      if (m.classes[name]) {
        return { kind: 'hostclass', module: t.module, name };
      }
      if (m.functions[name]) {
        return { kind: 'fn', module: t.module, name };
      }
      return m.constants[name] ? { kind: 'value', type: m.constants[name].type } : null;
    }
    if (t.kind === 'obj') {
      const uc = t.user && info.classes[t.user];
      if (uc && uc.methods[name]) {
        return { kind: 'usermethod', name, owner: t.user };
      }
      if (uc && uc.fields[name]) {
        return typeOfName(api, info, `self.${name}`, line, depth, t.user);
      }
      const c = classOf(api, t);
      return c && c.methods[name] ? { kind: 'method', name, owner: t, of: t } : null;
    }
    if (t.kind === 'super') {
      const base = hostBaseOf(api, info, t.name);
      const c = classOf(api, base);
      if (name === 'init' && c) {
        return { kind: 'init', owner: base };
      }
      if (c && c.methods[name]) {
        const of = { kind: 'obj', module: base.module, name: base.name, user: t.name };
        return { kind: 'method', name, owner: base, of };
      }
    }
    return null;
  }

  // A name's value from its assignments: the last one above the line that is known (or any, for a field)
  function typeOfName(api, info, name, line, depth, inClass = null) {
    const key = `${name}|${line}|${inClass}`;
    const memo = info.memo || (info.memo = new Map());
    if (memo.has(key)) {
      return memo.get(key);                        // (also the end of `a = a.setX(1)`: null while it is worked out)
    }
    memo.set(key, null);
    let found = null;
    for (const a of info.assigns) {
      if (a.name !== name || (inClass && info.classAt(a.line) !== inClass)) {
        continue;
      }
      if (!inClass && a.line > line && found) {
        break;
      }
      const lit = literalKind(a.rhs);
      const v = lit ? { kind: 'value', type: lit } : evalSteps(api, info, parseChain(rhsChain(a.rhs)), a.line, depth + 1);
      if (v && (v.kind === 'obj' || v.kind === 'value')) {
        found = v;
      }
    }
    memo.set(key, found);
    return found;
  }

  // A right-hand side that is one chain: `px.Rect(4, 4).setXY(1, 2)` -> as is; `a + b`, `f(x) * 2` -> ''
  function rhsChain(rhs) {
    const steps = parseChain(rhs);
    if (!steps) {
      return '';
    }
    let k = 0;
    let depth = 0;
    for (; k < rhs.length; k++) {
      const c = rhs[k];
      if (c === '(' || c === '[' || c === '{') {
        depth++;
      } else if (c === ')' || c === ']' || c === '}') {
        depth--;
      } else if (depth === 0 && !/[\w.:]/.test(c)) {
        break;
      }
    }
    return rhs.slice(k).trim() ? '' : rhs.slice(0, k);
  }

  // The data of a function value: { params, rest, doc, returns, overloads }
  function fnData(api, v) {
    if (!v) {
      return null;
    }
    if (v.kind === 'fn') {
      return v.module ? api.modules[v.module].functions[v.name] : api.basic[v.name];
    }
    if (v.kind === 'colonfn') {
      return api.colon[v.type][v.name];
    }
    if (v.kind === 'method') {
      const c = classOf(api, v.owner);
      return c && c.methods ? c.methods[v.name] : null;
    }
    return null;
  }

  // ---------------------------------------------------------------- the editor's questions

  // Before the cursor, after a dot or a colon: the members to offer -> { items } or null
  function membersAt(api, info, before, line) {
    const m = /([A-Za-z_]\w*)?$/.exec(before);
    const head = before.slice(0, before.length - (m[1] || '').length);
    if (head.endsWith(':')) {
      return colonAt(api, info, head.slice(0, -1), line);
    }
    if (!head.endsWith('.')) {
      return null;
    }
    const t = evalSteps(api, info, parseChain(chainBefore(head.slice(0, -1)) || ''), line);
    if (!t) {
      return null;
    }
    const items = [];
    if (t.kind === 'module') {
      const mod = api.modules[t.module];
      const prefix = mod.prefix || t.module;
      for (const [n, f] of Object.entries(mod.functions)) {
        items.push({ name: n, kind: 'function', fn: f, title: `${prefix}.${n}` });
      }
      for (const [n, c] of Object.entries(mod.constants)) {
        items.push({ name: n, kind: 'constant', doc: c.doc, type: c.type });
      }
      for (const [n, c] of Object.entries(mod.classes)) {
        items.push({ name: n, kind: 'class', fn: c.init, doc: c.doc, parent: c.parent, title: `${prefix}.${n}` });
      }
    } else if (t.kind === 'obj' || t.kind === 'super') {
      const user = t.kind === 'super' ? null : t.user;
      const host = t.kind === 'super' ? hostBaseOf(api, info, t.name) : t;
      const uc = user && info.classes[user];
      if (uc) {
        for (const [n, params] of Object.entries(uc.methods)) {
          items.push({ name: n, kind: 'usermethod', params, owner: user });
        }
        for (const n of Object.keys(uc.fields)) {
          items.push({ name: n, kind: 'field', owner: user });
        }
      }
      const c = classOf(api, host);
      if (c) {
        for (const [n, f] of Object.entries(c.methods)) {
          if (!items.some((x) => x.name === n)) {
            items.push({ name: n, kind: 'method', fn: f, owner: host.name, title: `${host.name}.${n}` });
          }
        }
        if (t.kind === 'super') {
          items.push({ name: 'init', kind: 'method', fn: c.init, owner: host.name, title: `${host.name}.init` });
        }
      }
    } else {
      return null;
    }
    return { items, type: t };
  }

  // After `x:`: the `:` functions of what x is (str, list or dict), or of all three when that is not known
  function colonAt(api, info, recv, line) {
    let types = null;
    const r = recv.replace(/\s+$/, '');
    if (/['"]$/.test(r)) {
      types = ['str'];
    } else if (/\}$/.test(r)) {
      let depth = 0;
      let k = r.length - 1;
      for (; k >= 0; k--) {
        if (r[k] === '}' || r[k] === ')' || r[k] === ']') {
          depth++;
        } else if (r[k] === '{' || r[k] === '(' || r[k] === '[') {
          depth--;
          if (depth === 0) {
            break;
          }
        }
      }
      const lit = k >= 0 ? literalKind(r.slice(k)) : null;
      types = lit ? [lit] : ['list', 'dict'];
    } else {
      const chain = chainBefore(r);
      if (!chain) {
        return null;
      }
      const t = evalSteps(api, info, parseChain(chain), line);
      if (t && t.kind === 'value') {
        types = api.colon[t.type] ? [t.type] : [];
      } else if (t && t.kind !== 'fn' && t.kind !== 'colonfn') {
        types = [];                                // a module, a class, an object: no `:` functions
      } else {
        types = Object.keys(api.colon);
      }
    }
    const items = [];
    for (const ty of types) {
      for (const [n, f] of Object.entries(api.colon[ty] || {})) {
        items.push({ name: n, kind: 'colonfn', fn: f, type: ty, title: `${COLON_TITLE[ty] || ty}:${n}`, many: types.length > 1 });
      }
    }
    return { items, types };
  }

  // A word not after a dot: the basic functions, `global`, the modules of the file and its imported names
  function namesAt(api, info) {
    const items = [];
    for (const [n, f] of Object.entries(api.basic)) {
      items.push({ name: n, kind: 'function', fn: f, title: n });
    }
    for (const [n, g] of Object.entries(api.globals)) {
      items.push({ name: n, kind: g.kind === 'constant' ? 'constant' : 'variable', doc: g.doc, type: g.type });
    }
    for (const [n, c] of Object.entries(api.classes || {})) {
      items.push({ name: n, kind: 'class', fn: c.init, doc: c.doc, parent: c.parent, title: n });
    }
    for (const [n, mod] of Object.entries(api.modules)) {
      if (mod.preloaded && info.aliases[n] === undefined) {
        items.push({ name: n, kind: 'module', module: n });
      }
    }
    for (const [local, n] of Object.entries(info.aliases)) {
      if (api.modules[n]) {
        items.push({ name: local, kind: 'module', module: n });
      }
    }
    for (const [local, d] of Object.entries(info.direct)) {
      const m = api.modules[d.module];
      const c = m && m.classes[d.name];
      const f = m && m.functions[d.name];
      if (c || f) {
        items.push({ name: local, kind: c ? 'class' : 'function', fn: c ? c.init : f, doc: c ? c.doc : '',
          title: `${m.prefix || d.module}.${d.name}` });
      }
    }
    return items;
  }

  // `import ` and a word: the modules a file can import
  function importsAt(api, before) {
    if (!/^\s*import\s+\w*$/.test(before)) {
      return null;
    }
    return Object.entries(api.modules).filter(([, m]) => m.importable).map(([n]) => ({ name: n, kind: 'module', module: n }));
  }

  // Inside a call before the cursor: { callee: value, arg: the argument's number from 0 } or null
  function callAt(api, info, textBefore, line) {
    let depth = 0;
    let arg = 0;
    for (let k = textBefore.length - 1; k >= 0; k--) {
      const c = textBefore[k];
      if (c === ')' || c === ']' || c === '}') {
        depth++;
      } else if (c === '[' || c === '{') {
        if (depth === 0) {
          return null;                           // in a list or a dict, not directly in the call
        }
        depth--;
      } else if (c === '(') {
        if (depth === 0) {
          const chain = chainBefore(textBefore.slice(0, k));
          const steps = parseChain(chain || '');
          if (!steps || !chain) {
            return null;
          }
          return { callee: evalSteps(api, info, steps, line), arg, chain };
        }
        depth--;
      } else if (c === ',' && depth === 0) {
        arg++;
      }
    }
    return null;
  }

  // The function a value stands for: { title, fn, doc } or null
  function signatureOf(api, info, v) {
    if (!v) {
      return null;
    }
    if (v.kind === 'fn') {
      const prefix = v.module ? `${api.modules[v.module].prefix || v.module}.` : '';
      return { title: `${prefix}${v.name}`, fn: fnData(api, v) };
    }
    if (v.kind === 'colonfn') {
      return { title: `${COLON_TITLE[v.type] || v.type}:${v.name}`, fn: fnData(api, v) };
    }
    if (v.kind === 'hostclass') {
      const c = classOf(api, v);
      const prefix = v.module ? `${api.modules[v.module].prefix || v.module}.` : '';
      return { title: `${prefix}${v.name}`, fn: c.init, doc: c.doc };
    }
    if (v.kind === 'method') {
      return { title: `${v.owner.name}.${v.name}`, fn: classOf(api, v.owner).methods[v.name] };
    }
    if (v.kind === 'init') {
      return { title: `super.init → ${v.owner.name}`, fn: classOf(api, v.owner).init };
    }
    if (v.kind === 'userclass') {
      const c = info.classes[v.name];
      const base = hostBaseOf(api, info, v.name);
      if (c && !c.methods.init && base) {
        return { title: `${v.name} (${base.name})`, fn: classOf(api, base).init };
      }
    }
    return null;
  }

  // ---------------------------------------------------------------- words for the user

  const paramText = (p) => (p.type && p.name !== p.type ? `${p.name}: ${p.type}` : p.name);
  function paramsText(params, rest) {
    if (!params) {
      return '…';
    }
    const parts = params.map((p) => (p.optional ? `[${paramText(p)}]` : paramText(p)));
    if (rest) {
      parts.push('…');
    }
    return parts.join(', ');
  }
  function shortParams(fn) {
    if (!fn || !fn.params) {
      return '(…)';
    }
    const one = (ps) => ps.map((p) => (p.optional ? `[${p.name}]` : p.name)).join(', ');
    if (fn.overloads) {
      return fn.overloads.map((o) => `(${one(o)})`).join(' | ');
    }
    const parts = fn.params.map((p) => (p.optional ? `[${p.name}]` : p.name));
    if (fn.rest) {
      parts.push('…');
    }
    return `(${parts.join(', ')})`;
  }
  const returnsText = (fn) => (fn && fn.returns ? ` → ${KIND_WORD[fn.returns] || fn.returns}` : '');

  // ---------------------------------------------------------------- Monaco

  function register(monaco, getApi) {
    const L = monaco.languages;
    let cache = { model: null, version: -1, info: null };
    const infoOf = (model) => {
      if (cache.model !== model || cache.version !== model.getVersionId()) {
        cache = { model, version: model.getVersionId(), info: analyze(model.getValue()) };
      }
      return cache.info;
    };
    const textBefore = (model, pos, lines) => {
      const from = Math.max(1, pos.lineNumber - lines);
      const out = [];
      for (let n = from; n <= pos.lineNumber; n++) {
        const l = model.getLineContent(n);
        out.push(maskLine(n === pos.lineNumber ? l.slice(0, pos.column - 1) : l));
      }
      return out.join('\n');
    };
    const docOf = (title, fn, extra) => {
      const parts = [];
      if (fn && fn.overloads) {
        parts.push('```\n' + fn.overloads.map((o) => `${title}(${paramsText(o, false)})`).join('\n') + returnsText(fn) + '\n```');
      } else if (fn) {
        parts.push('```\n' + `${title}(${paramsText(fn.params, fn.rest)})${returnsText(fn)}` + '\n```');
      }
      const words = (fn && fn.doc) || extra;
      if (words) {
        parts.push(words);
      }
      return { value: parts.join('\n\n') };
    };

    L.registerCompletionItemProvider('sofia', {
      triggerCharacters: ['.', ':'],
      provideCompletionItems(model, pos) {
        const api = getApi();
        if (!api) {
          return { suggestions: [] };
        }
        const raw = model.getLineContent(pos.lineNumber).slice(0, pos.column - 1);
        const scanned = scanLine(raw);
        if (scanned.open) {
          return { suggestions: [] };               // in a string or a comment
        }
        const before = scanned.text;
        const info = infoOf(model);
        const word = model.getWordUntilPosition(pos);
        const range = new monaco.Range(pos.lineNumber, word.startColumn, pos.lineNumber, word.endColumn);
        const K = L.CompletionItemKind;
        const snippet = L.CompletionItemInsertTextRule.InsertAsSnippet;
        const hints = { id: 'editor.action.triggerParameterHints', title: '' };
        const call = (name, fn) => (fn && fn.params && !fn.params.length && !fn.rest && !fn.overloads
          ? { insertText: `${name}()` }
          : { insertText: `${name}($0)`, insertTextRules: snippet, command: hints });
        const item = (it) => {
          const sort = `1${it.name.toLowerCase()}`;
          if (it.kind === 'constant' || it.kind === 'variable') {
            return { label: { label: it.name, description: it.type }, kind: it.kind === 'constant' ? K.Constant : K.Variable,
              insertText: it.name, range, documentation: { value: it.doc || '' }, sortText: sort };
          }
          if (it.kind === 'module') {
            const m = api.modules[it.module];
            const what = m.preloaded ? '미리 준비된 모듈' : it.name === it.module ? '모듈' : `모듈 ${it.module}`;
            return { label: { label: it.name, description: what }, kind: K.Module, insertText: it.name, range, sortText: sort };
          }
          if (it.kind === 'field') {
            return { label: { label: it.name, description: it.owner }, kind: K.Field, insertText: it.name, range, sortText: `0${it.name}` };
          }
          if (it.kind === 'usermethod') {
            return Object.assign({ label: { label: it.name, detail: `(${it.params.join(', ')})`, description: it.owner },
              kind: K.Method, range, sortText: `0${it.name}` }, it.params.length
              ? { insertText: `${it.name}($0)`, insertTextRules: snippet }
              : { insertText: `${it.name}()` });
          }
          const isClass = it.kind === 'class';
          const desc = isClass ? (it.parent ? `class < ${it.parent}` : 'class')
            : it.kind === 'colonfn' ? (it.many ? KIND_WORD[it.type] : '') + returnsText(it.fn) : (it.owner || '') + returnsText(it.fn);
          return Object.assign({
            label: { label: it.name, detail: shortParams(it.fn), description: desc.trim() },
            kind: isClass ? K.Class : it.kind === 'function' ? K.Function : K.Method,
            range,
            sortText: it.kind === 'colonfn' && it.many ? `1${it.name.toLowerCase()}${it.type}` : sort,
            documentation: docOf(it.title || it.name, it.fn, it.doc),
          }, call(it.name, it.fn));
        };
        const imp = importsAt(api, before);
        if (imp) {
          return { suggestions: imp.map(item) };
        }
        const r = membersAt(api, info, before, pos.lineNumber - 1);
        if (r) {
          // the same name of two kinds after an unknown `x:` (contains, slice …): one entry per kind
          return { suggestions: r.items.map(item) };
        }
        if (/[.:]\s*\w*$/.test(before) || !word.word) {
          return { suggestions: [] };
        }
        // A word: the names Sofia gives, then the file's words. Monaco asks the providers in groups and stops at the
        // first that gives anything, so the file's words must come from here too.
        const typed = word.word.toLowerCase();
        const out = namesAt(api, info).filter((it) => it.name.toLowerCase().startsWith(typed[0])).map(item);
        const have = new Set(out.map((x) => x.label.label));
        for (const w of info.words()) {
          if (!have.has(w) && w !== word.word && w.toLowerCase().startsWith(typed[0])) {
            out.push({ label: w, kind: K.Text, insertText: w, range, sortText: `9${w}` });
          }
        }
        return { suggestions: out };
      },
    });

    L.registerSignatureHelpProvider('sofia', {
      signatureHelpTriggerCharacters: ['(', ','],
      signatureHelpRetriggerCharacters: [','],
      provideSignatureHelp(model, pos) {
        const api = getApi();
        if (!api) {
          return null;
        }
        const info = infoOf(model);
        const c = callAt(api, info, textBefore(model, pos, 20), pos.lineNumber - 1);
        const s = c && signatureOf(api, info, c.callee);
        if (!s || !s.fn || !s.fn.params) {
          return null;
        }
        const ways = s.fn.overloads ? s.fn.overloads.map((o) => ({ params: o, rest: false })) : [s.fn];
        const signatures = ways.map((w) => {
          const labels = w.params.map((p) => (p.optional ? `[${paramText(p)}]` : paramText(p)));
          if (w.rest) {
            labels.push('…');
          }
          return {
            label: `${s.title}(${labels.join(', ')})${returnsText(s.fn)}`,
            documentation: { value: s.fn.doc || s.doc || '' },
            parameters: labels.map((l) => ({ label: l })),
          };
        });
        let active = ways.findIndex((w) => w.params.length > c.arg || w.rest);
        if (active < 0) {
          active = ways.length - 1;
        }
        const w = ways[active];
        return {
          value: {
            signatures,
            activeSignature: active,
            activeParameter: w.rest ? Math.min(c.arg, w.params.length) : Math.min(c.arg, Math.max(0, w.params.length - 1)),
          },
          dispose() {},
        };
      },
    });

    L.registerHoverProvider('sofia', {
      provideHover(model, pos) {
        const api = getApi();
        const word = model.getWordAtPosition(pos);
        if (!api || !word) {
          return null;
        }
        const info = infoOf(model);
        const line = maskLine(model.getLineContent(pos.lineNumber));
        if (line.slice(word.startColumn - 1, word.endColumn - 1) !== word.word) {
          return null;                               // in a string or a comment
        }
        const chain = chainBefore(line.slice(0, word.endColumn - 1));
        if (!chain) {
          return null;
        }
        const v = evalSteps(api, info, parseChain(chain), pos.lineNumber - 1);
        const range = new monaco.Range(pos.lineNumber, word.startColumn, pos.lineNumber, word.endColumn);
        if (v && v.kind === 'module') {
          const m = api.modules[v.module];
          return { range, contents: [{ value: `**${v.module}** ${m.preloaded ? '미리 준비된 모듈' : '모듈'}` }] };
        }
        const s = signatureOf(api, info, v);
        if (s) {
          return { range, contents: [docOf(s.title, s.fn, s.doc)] };
        }
        if (v && v.kind === 'obj' && v.name) {
          const what = v.user ? `${v.user} (${v.name})` : v.name;
          return { range, contents: [{ value: `${word.word}: **${what}**` }] };
        }
        if (v && v.kind === 'value' && chain === word.word) {
          const g = api.globals && api.globals[word.word];
          const head = `${word.word}: ${KIND_WORD[v.type] || v.type}`;
          return { range, contents: [{ value: g && g.doc ? `${head}\n\n${g.doc}` : head }] };
        }
        return null;
      },
    });
  }

  // The lists together: the standard library and the modules of hosts.
  //   joinApis(std, [{ module: 'pixel', prefix: 'px', api }, …])   (a list: one entry for each host module)  api: { functions, constants, classes } (null: none came)
  function joinApis(std, hosts) {
    const api = { modules: Object.assign({}, std ? std.modules : {}), colon: std ? std.colon : {}, basic: std ? std.basic : {},
      globals: std ? std.globals : {}, classes: std && std.classes ? Object.assign({}, std.classes) : {} };
    const list = Array.isArray(hosts) ? hosts : [];
    for (const h of list) {
      if (h && h.api && h.module) {
        api.modules[h.module] = { functions: h.api.functions, constants: h.api.constants, classes: h.api.classes,
          importable: true, prefix: h.prefix || h.module };
      }
    }
    return api;
  }

  const exported = { scanLine, maskLine, chainBefore, parseChain, literalKind, analyze, evalSteps, membersAt, colonAt, namesAt,
    importsAt, callAt, signatureOf, hostBaseOf, register, shortParams, paramsText, joinApis };
  if (typeof module === 'object' && module.exports) {
    module.exports = exported;
  } else {
    root.SofiaComplete = exported;
  }
})(typeof window !== 'undefined' ? window : globalThis);
