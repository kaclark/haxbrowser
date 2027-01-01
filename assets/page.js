// SPDX-License-Identifier: GPL-3.0-or-later
// Runs in a WebKit isolated script world. The page cannot replace the registry.
(() => {
  const send = (type, detail = '') => window.webkit.messageHandlers.hax.postMessage({type, detail});
  if (location.href === 'about:blank') {
    document.addEventListener('click', e => {
      const tile = e.target.closest('button[data-app]');
      if (tile) send('launch', tile.dataset.app);
    });
  }
  if (isSecureContext && /^https?:$/.test(location.protocol)) {
    let manifest = false;
    const checkManifest = () => {
      const found = !!document.querySelector('link[rel~="manifest" i][href]');
      if (found !== manifest) {
        manifest = found;
        send('manifest', found ? 'yes' : 'no');
      }
    };
    window.addEventListener('pageshow', event => {
      if (event.persisted) manifest = false;
      checkManifest();
    });
    document.addEventListener('DOMContentLoaded', () => {
      checkManifest();
      if (document.head) new MutationObserver(checkManifest).observe(document.head,
        {childList:true, subtree:true, attributes:true, attributeFilter:['rel','href']});
    });
  }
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
  function hintCodes(n,p) {
    const chars = p.chars.length > 1 ? p.chars : 'asdfghjkl', base = chars.length;
    let width = p.width;
    while (base ** width < n) width++;
    const short = !p.scatter || width === p.width ? 0 : Math.floor((base ** width - n) / (base - 1));
    const groups = Array.from({length:base}, () => []);
    for (let i = 0; i < n; i++) {
      let v = i < short ? i : short * base + i - short, code = '';
      for (let j = 0; j < width - (i < short); j++) {
        code = chars[v % base] + code;
        v = Math.floor(v / base);
      }
      groups[p.scatter ? i % base : 0].push(code);
    }
    return groups.flat();
  }
  let hints = [];
  function clear() {
    for (const h of hints) h.tag.remove();
    hints = [];
  }
  let lastHint;
  function hint(p) {
    lastHint = p;
    const action = p.cmd.split(' ');
    const linkOnly = /tab|links|window|download|yank/.test(p.cmd);
    const images = action.includes('images');
    if (!p.prefix) {
      clear();
      const targets = (images ? [...document.images].filter(visible) : items()).filter(el => {
        if (action.includes('inputs') && !editable(el)) return false;
        const r = el.getBoundingClientRect();
        return (!linkOnly || images || el.matches('a[href]')) && r.bottom > 0 && r.right > 0
          && r.top < innerHeight && r.left < innerWidth && !el.disabled;
      });
      const codes = hintCodes(targets.length,p);
      hints = targets.map((el,i) => {
        const tag = document.createElement('span'), r = el.getBoundingClientRect();
        tag.style.cssText = 'all:initial;position:fixed;z-index:2147483647;pointer-events:none;background:#ffe58c;color:#201e28;font:bold 14px monospace;padding:2px 5px;border-radius:4px;box-shadow:0 1px 5px #0008';
        tag.style.left = Math.max(0,r.left) + 'px';
        tag.style.top = Math.max(0,r.top - 5) + 'px';
        tag.style.backgroundColor = p.bg;
        tag.style.color = p.fg;
        tag.textContent = p.upper ? codes[i].toUpperCase() : codes[i];
        document.documentElement.append(tag);
        return {tag, el, code:codes[i]};
      });
    }
    for (const h of hints) h.tag.style.display = h.code.startsWith(p.prefix) ? 'block' : 'none';
    const hit = hints.find(h => h.code === p.prefix);
    if (hit || !hints.some(h => h.code.startsWith(p.prefix))) {
      clear();
      const rapid = hit && action.includes('--rapid');
      if (!rapid) send('normal');
      if (!hit) return;
      const url = String(images ? hit.el.src : hit.el.href);
      if (action.includes('tab-bg')) send('background',url);
      else if (action.includes('tab') || action.includes('tab-fg')) send('new',url);
      else if (action.includes('window')) send('window',url);
      else if (action.includes('fill')) send('fill',url);
      else if (action.includes('download')) send('download',url);
      else if (action.includes('yank')) send('yank',url);
      else if (action.includes('yank-primary')) send('primary',url);
      else if (action.includes('hover')) hit.el.dispatchEvent(new MouseEvent('mouseover',{bubbles:true}));
      else if (images) location.assign(url);
      else { hit.el.focus(); hit.el.click(); }
      if (rapid) hint({...p,prefix:''});
    }
  }
  const marks = new Map();
  let extending = false;
  function caret({cmd,count}) {
    const sel = getSelection();
    const [action,arg] = cmd.split(' ');
    if (action === 'enter') {
      extending = false;
      if (!sel.rangeCount || !sel.anchorNode) {
        const walker = document.createTreeWalker(document.body,NodeFilter.SHOW_TEXT);
        for (let node; (node = walker.nextNode());) {
          if (node.textContent.trim() && visible(node.parentElement)) { sel.collapse(node,0); break; }
        }
      }
      return;
    }
    if (action === 'leave' || action === 'selection-drop') {
      extending = false;
      if (sel.rangeCount) sel.collapseToEnd();
      return;
    }
    if (action === 'selection-toggle') {
      extending = !extending;
      if (arg === '--line') {
        sel.modify('move','backward','lineboundary');
        sel.modify('extend','forward','lineboundary');
      }
      return;
    }
    if (action === 'selection-reverse') {
      if (sel.rangeCount) sel.setBaseAndExtent(sel.focusNode,sel.focusOffset,sel.anchorNode,sel.anchorOffset);
      return;
    }
    if (action === 'selection-follow') {
      const el = sel.focusNode?.parentElement?.closest('a') || document.activeElement;
      if (el?.href && arg === '-t') send('new',el.href);
      else el?.click();
      return;
    }
    const dir = action.includes('prev') || action.includes('start-of-line') ||
      action.includes('start-of-document') ? 'backward' : 'forward';
    const granularity = action.endsWith('document') ? 'documentboundary' :
      action.endsWith('block') ? 'paragraph' : action.endsWith('word') ? 'word' :
      action.endsWith('line') ? (action.includes('-of-') ? 'lineboundary' : 'line') : 'character';
    for (let i=0;i<count;i++) sel.modify(extending?'extend':'move',dir,granularity);
    if (action.endsWith('block')) sel.modify(extending?'extend':'move',action.includes('end-')?'forward':'backward','paragraphboundary');
    if (sel.rangeCount) {
      const r = sel.getRangeAt(0).getBoundingClientRect();
      if (r.top<0 || r.bottom>innerHeight) scrollBy(0,r.top-innerHeight/2);
    }
  }
  function motion({cmd,count}) {
    const [kind,a,b] = cmd.split(' '), n = count || 1, step = n*64;
    if (kind==='scroll') scrollBy(a==='left'?-step:a==='right'?step:0,a==='up'?-step:a==='down'?step:0);
    if (kind==='scroll-page') scrollBy(n*Number(a)*innerWidth,n*Number(b)*innerHeight);
    if (kind==='scroll-px') scrollBy(n*Number(a),n*Number(b));
    if (kind==='scroll-to-perc') scrollTo(0,(count||Number(a||100))*(document.scrollingElement.scrollHeight-innerHeight)/100);
    if (kind==='scroll-to-anchor') document.getElementById(a)?.scrollIntoView();
  }
  function navigate({cmd,count}) {
    const [target,tab] = cmd.split(' ');
    let dest;
    if (target==='up') {
      dest = new URL(location);
      dest.search = dest.hash = '';
      for (let i=0;i<count;i++) dest = new URL(dest.pathname.endsWith('/')?'../':'.',dest);
    } else if (target==='increment' || target==='decrement') {
      dest = new URL(location);
      const adjust = str => str.replace(/\d+(?!.*\d)/,s=>String(Math.max(0,Number(s)+(target==='increment'?count:-count))).padStart(s.length,'0'));
      if (/\d/.test(dest.search)) dest.search = adjust(dest.search);
      else dest.pathname = adjust(dest.pathname);
    } else if (target==='prev' || target==='next') {
      const re = target==='next' ? /^(next|more|older|[»›→>])/i : /^(prev|newer|[«‹←<])/i;
      dest = document.querySelector('a[rel~="'+target+'"],link[rel~="'+target+'"]')?.href ||
        [...document.links].find(el=>re.test(label(el)))?.href;
    }
    if (dest && /^https?:/.test(String(dest))) {
      if (tab) send('new',String(dest));
      else location.assign(String(dest));
    }
  }
  globalThis.hax = (op,p) => {
    if (op === 'motion') return motion(p);
    if (op === 'caret') return caret(p);
    if (op === 'copy') return send(p.cmd,getSelection().toString());
    if (op === 'mark') { marks.set(p.cmd,[scrollX,scrollY]); return; }
    if (op === 'jump') { if (marks.has(p.cmd)) scrollTo(...marks.get(p.cmd)); return; }
    if (op === 'navigate') return navigate(p);
    if (op === 'click-selector') {
      const [filter,...rest] = p.cmd.split(' '), value = rest.join(' ');
      let hit;
      if (filter === 'focused') hit = document.activeElement;
      else if (filter === 'position') hit = document.elementFromPoint(...value.split(',').map(Number));
      else if (filter === 'id') hit = document.getElementById(value);
      else {
        const matches = document.querySelectorAll(filter==='css' ? value : p.cmd);
        if (matches.length===1) hit = matches[0];
      }
      if (hit) { hit.focus(); hit.click(); }
      else send('notice','Expected one element');
      return;
    }
    if (op === 'key') { document.activeElement.dispatchEvent(new KeyboardEvent('keydown',{key:p.cmd.replace(/[<>]/g,''),bubbles:true})); return; }
    if (op === 'follow') {
      const hit = hints.find(h=>h.code.startsWith(lastHint.prefix));
      if (hit) hint({...lastHint,prefix:hit.code});
      return;
    }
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
    if (op === 'click') {
      // Let the controller verify focus before opening a new app window.
      const tile = location.href === 'about:blank' && el.closest('button[data-app]');
      if (tile) return {launchApp:tile.dataset.app};
      el.click();
    }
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
