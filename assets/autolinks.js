// SPDX-License-Identifier: GPL-3.0-or-later
// Top-frame isolated world. Never parse page text as HTML.
(() => {
  if (!/^https?:$/.test(location.protocol) || !document.body) return;
  const plain = document.contentType === 'text/plain';
  if (!plain && document.contentType !== 'text/html') return;

  // WebKit wraps text/plain documents in a pre element.
  const skip = 'a,button,input,textarea,select,option,label,summary,script,style,noscript,' +
    'template,code,kbd,samp,svg,math,canvas,[contenteditable],[onclick],[role=button],' +
    '[role=link],[role=textbox],[inert],[aria-hidden=true]' + (plain ? '' : ',pre');
  const pattern = /\b(?:https?:\/\/|www\.)[^\s<>"'`\\{}“”‘’…]+/gi;

  function trimURL(text) {
    let round = 0, square = 0;
    for (let i = 0; i < text.length; ++i) {
      const c = text[i];
      if (c === '(') ++round;
      if (c === '[') ++square;
      if ((c === ')' && --round < 0) || (c === ']' && --square < 0)) {
        text = text.slice(0, i);
        break;
      }
    }
    return text.replace(/[.,;:!?*]+$/, '');
  }

  function linkify(node) {
    const text = node.data;
    let offset = 0, fragment;
    for (const match of text.matchAll(pattern)) {
      if (match.index && /[@./]/.test(text[match.index - 1])) continue;
      if (match[0].length > 4096) continue;
      const label = trimURL(match[0]);
      let url;
      try {
        url = new URL(/^www\./i.test(label) ? 'https://' + label : label);
      } catch { continue; }
      if (!['http:', 'https:'].includes(url.protocol) || url.username || url.password) continue;
      if (/^www\./i.test(label) && !/^www\..+\./i.test(url.hostname)) continue;
      const link = document.createElement('a');
      link.className = 'hax-autolink';
      link.href = url.href;
      link.textContent = label;
      fragment ??= document.createDocumentFragment();
      fragment.append(text.slice(offset, match.index), link);
      offset = match.index + label.length;
    }
    if (fragment) {
      fragment.append(text.slice(offset));
      node.replaceWith(fragment);
    }
  }

  function scan(root) {
    if (!root.isConnected || document.designMode === 'on') return;
    const parent = root.nodeType === Node.TEXT_NODE ? root.parentElement : root;
    if (!(parent instanceof HTMLElement) || parent.closest(skip)) return;
    if (root.nodeType === Node.TEXT_NODE) return linkify(root);
    const walker = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT, {
      acceptNode(node) {
        if (node.nodeType === Node.TEXT_NODE) return NodeFilter.FILTER_ACCEPT;
        return node.matches(skip) ? NodeFilter.FILTER_REJECT : NodeFilter.FILTER_SKIP;
      }
    });
    // Advance the walker before replacing the current text node.
    for (let node = walker.nextNode(); node;) {
      const next = walker.nextNode();
      linkify(node);
      node = next;
    }
  }

  scan(document.body);
  const observer = new MutationObserver(changes => {
    const roots = new Set();
    for (const change of changes) {
      if (change.type === 'characterData') roots.add(change.target);
      else for (const child of change.addedNodes) roots.add(child);
    }
    // Ignore the text fragments and anchors we create ourselves.
    observer.disconnect();
    for (const root of roots) scan(root);
    watch();
  });
  function watch() {
    observer.observe(document.body, {subtree:true, childList:true, characterData:true});
  }
  watch();
})();
