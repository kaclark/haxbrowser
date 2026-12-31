// SPDX-License-Identifier: GPL-3.0-or-later
// Runs in a WebKit isolated script world. The page cannot replace the registry.
(() => {
  const send = (type, detail = '') => window.webkit.messageHandlers.hax.postMessage({type, detail});
  const editable = el => el && (el.matches('input,textarea,select') || el.isContentEditable);
  document.addEventListener('focusin', e => send(editable(e.target) ? 'insert' : 'normal'), true);
  document.addEventListener('focusout', () => send('normal'), true);
  window.addEventListener('error', e => {
    if (e.message) send('error', e.message.slice(0, 512));
  });
  const controls = 'a[href],button,input,textarea,select,summary,[contenteditable=true],[tabindex],[onclick],[role=button],[role=link],[role=checkbox],[role=menuitem],[role=tab],[role=combobox],[role=switch],[role=radio],[role=option]';
  const visible = el => {
    const rect = el.getBoundingClientRect();
    return rect.width > 0 && rect.height > 0 && getComputedStyle(el).visibility === 'visible'
      && !el.closest('[hidden],[inert]');
  };
  const items = () => [...document.querySelectorAll(controls)].filter(visible);
  const label = el => (el.getAttribute('aria-label') ||
    (el.getAttribute('aria-labelledby') || '').split(/\s+/).map(id => document.getElementById(id)?.innerText).join(' ').trim() ||
    el.labels?.[0]?.innerText || el.placeholder || el.alt || el.title ||
    (el.matches('input[type=submit],input[type=button]') ? el.value : '') ||
    el.innerText || el.querySelector('img')?.alt || el.name || '').trim().replace(/\s+/g,' ').slice(0,180);
  const nonce = crypto.getRandomValues(new Uint32Array(2)).join('-');
  const byNode = new WeakMap(), byRef = new Map();
  let serial = 0;
  function describe(el) {
    let ref = byNode.get(el);
    if (!ref) {
      ref = nonce + ':' + (++serial);
      byNode.set(el, ref);
    }
    byRef.set(ref, new WeakRef(el));
    if (byRef.size > 5000) byRef.delete(byRef.keys().next().value);
    const role = el.getAttribute('role') || (el.matches('input') ? el.type : el.localName);
    const result = {ref, role, name: label(el)};
    if (el.matches('a[href]')) result.href = String(el.href).slice(0, 500);
    if (el.matches('select')) result.options = [...el.options].slice(0, 60).map(o =>
      ({value:o.value.slice(0,150), name:o.label.slice(0,150), selected:o.selected}));
    if (el.matches(':disabled,[aria-disabled=true]')) result.disabled = true;
    if (el.matches('input[type=checkbox],input[type=radio]')) result.checked = el.checked;
    if (el === document.activeElement) result.focused = true;
    return result;
  }
  function resolve(p) {
    let el;
    if (p.ref) {
      el = byRef.get(p.ref)?.deref();
      if (!el?.isConnected || el.ownerDocument !== document) throw Error('Stale ref. Take another snapshot.');
    } else if (p.selector) {
      const matches = document.querySelectorAll(p.selector);
      if (matches.length !== 1) throw Error('Expected one match, found ' + matches.length);
      el = matches[0];
    }
    if (el && !visible(el)) throw Error('Element is hidden');
    return el;
  }

  // Variable-length, prefix-free home-row hints, ported from qutebrowser
  // browser/hints.py (_hint_scattered, _number_to_hint_str, _shuffle_hints).
  // SPDX-FileCopyrightText: Freya Bruhin (The Compiler) <mail@qutebrowser.org>
  function hintCodes(n) {
    const chars = 'asdfghjkl', base = chars.length;
    let width = 1;
    while (base ** width < n) width++;
    const short = width === 1 ? 0 : Math.floor((base ** width - n) / (base - 1));
    const groups = Array.from({length:base}, () => []);
    for (let i = 0; i < n; i++) {
      let v = i < short ? i : short * base + i - short, code = '';
      for (let j = 0; j < width - (i < short); j++) {
        code = chars[v % base] + code;
        v = Math.floor(v / base);
      }
      groups[i % base].push(code);
    }
    return groups.flat();
  }
  let hints = [];
  function clear() {
    for (const h of hints) h.tag.remove();
    hints = [];
  }
  function hint(p) {
    if (!p.prefix) {
      clear();
      const targets = items().filter(el => {
        const r = el.getBoundingClientRect();
        return (!p.tab || el.matches('a[href]')) && r.bottom > 0 && r.right > 0
          && r.top < innerHeight && r.left < innerWidth && !el.disabled;
      });
      const codes = hintCodes(targets.length);
      hints = targets.map((el,i) => {
        const tag = document.createElement('span'), r = el.getBoundingClientRect();
        tag.style.cssText = 'all:initial;position:fixed;z-index:2147483647;pointer-events:none;background:#ffe58c;color:#201e28;font:bold 14px monospace;padding:2px 5px;border-radius:4px;box-shadow:0 1px 5px #0008';
        tag.style.left = Math.max(0,r.left) + 'px';
        tag.style.top = Math.max(0,r.top - 5) + 'px';
        tag.textContent = codes[i];
        document.documentElement.append(tag);
        return {tag, el, code:codes[i]};
      });
    }
    for (const h of hints) h.tag.style.display = h.code.startsWith(p.prefix) ? 'block' : 'none';
    const hit = hints.find(h => h.code === p.prefix);
    if (hit || !hints.some(h => h.code.startsWith(p.prefix))) {
      clear();
      send('normal');
      if (hit && p.tab) send('new', String(hit.el.href));
      else if (hit) { hit.el.focus(); hit.el.click(); }
    }
  }
  globalThis.hax = (op,p) => {
    if (op === 'hint') return hint(p);
    if (op === 'unhint') return clear();
    if (op === 'clear') { clear(); document.activeElement?.blur(); return; }
    if (op === 'first') { items().find(el => editable(el) && !el.disabled)?.focus(); return; }
    if (op === 'wait') {
      const ready = document.readyState === 'complete' && (!p.url || location.href === p.url) &&
      (!p.selector || [...document.querySelectorAll(p.selector)].some(visible)) &&
      (!p.text || document.body?.innerText.includes(p.text));
      return {ready, document:ready ? nonce : ''};
    }
    if (op === 'snapshot') {
      const all = items(), start = p.offset || 0;
      return {title:document.title, url:location.href, scrollY, height:document.documentElement.scrollHeight,
        text:document.body?.innerText.slice(0,1600), total:all.length,
        controls:all.slice(start,start+100).map(describe)};
    }
    const el = resolve(p);
    if (op === 'read') {
      const text = (el || document.body)?.innerText || '', start = p.offset || 0;
      return {text:text.slice(start,start+(p.limit || 8000)), length:text.length};
    }
    if (op === 'scroll') {
      if (el) el.scrollIntoView({block:'center'});
      if (p.x || p.y) scrollBy(p.x || 0,p.y || 0);
      return {x:scrollX,y:scrollY};
    }
    if (el?.matches(':disabled,[aria-disabled=true]')) throw Error('Control disabled');
    el?.scrollIntoView({block:'nearest'});
    el?.focus();
    if (op === 'click') el.click();
    if (op === 'fill' || op === 'select') {
      if (op === 'select') {
        if (!el.matches('select') || ![...el.options].some(o => o.value === p.value && !o.matches(':disabled')))
          throw Error('Option unavailable');
        el.value = p.value;
      } else if (el.isContentEditable) el.textContent = p.text;
      else {
        if (el.readOnly || !el.matches('textarea,input') || ['password','file','hidden','checkbox','radio','submit','button','reset','image'].includes(el.type))
          throw Error('Expected an editable non-secret text field');
        el.value = p.text;
        if (el.value !== p.text) throw Error('Value rejected by control');
      }
      el.dispatchEvent(new InputEvent('input',{bubbles:true,composed:true,inputType:'insertReplacementText'}));
      el.dispatchEvent(new Event('change',{bubbles:true}));
    }
    return {ok:true};
  };
})();
