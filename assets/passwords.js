// SPDX-License-Identifier: GPL-3.0-or-later
// Only installed in the top frame, in a separate WebKit script world.
(() => {
  if (!isSecureContext || !/^https?:$/.test(location.protocol) || self.origin !== location.origin) return;
  const send = (op, args) =>
    window.webkit.messageHandlers.login.postMessage({op, origin: self.origin, ...args}).catch(() => {});
  const edited = new WeakSet();
  const filled = new Set();
  let generation = 0;
  function visible(input) {
    if (!input.isConnected || input.matches(':disabled,[readonly]') || input.closest('[hidden],[inert]'))
      return false;
    const box = input.getBoundingClientRect();
    if (box.width <= 1 || box.height <= 1) return false;
    if (input.checkVisibility) return input.checkVisibility({checkOpacity:true, checkVisibilityCSS:true});
    return getComputedStyle(input).visibility === 'visible' && getComputedStyle(input).opacity !== '0';
  }

  // A focused control identifies its form. For a manual command with no focus,
  // require a single unambiguous password field in the document.
  function fields(target, form) {
    const inputs = [...document.querySelectorAll('input')];
    if (form === undefined && target instanceof HTMLInputElement) form = target.form;
    const passwords = inputs.filter(el => el.type === 'password' &&
      (form === undefined || form === el.form));
    if (passwords.length !== 1) return;
    const pass = passwords[0];
    if (!visible(pass) || /\b(new-password|one-time-code)\b/i.test(pass.autocomplete)) return;
    form = pass.form;
    if (form) {
      const safe = el => {
        const action = el.getAttribute('formaction') ?? form.getAttribute('action');
        const method = el.getAttribute('formmethod') || form.getAttribute('method') || 'get';
        if (pass.name && method.toLowerCase() !== 'post') return false;
        try {
          return new URL(action || location.href, document.baseURI).origin === self.origin;
        } catch { return false; }
      };
      if (!safe(form) || [...form.elements].some(el =>
        el.matches('[formaction],[formmethod]') && !safe(el))) return;
    }
    const names = inputs.slice(0, inputs.indexOf(pass)).filter(el =>
      el.form === form && ['email','text','tel'].includes(el.type) &&
      !/\b(one-time-code|new-password)\b/i.test(el.autocomplete) && visible(el));
    const user = names.find(el => /\busername\b/i.test(el.autocomplete)) || names.at(-1);
    if (target && target !== pass && target !== user) return;
    return {user, pass};
  }

  function put(el, value) {
    el.value = value;
    el.dispatchEvent(new InputEvent('input', {bubbles:true, composed:true, inputType:'insertReplacementText'}));
    el.dispatchEvent(new Event('change', {bubbles:true}));
  }
  async function fill(target, manual = false) {
    const pair = fields(target);
    if (!pair || pair.pass.value) {
      if (manual) send('missing');
      return;
    }
    const {pass, user} = pair;
    const token = ++generation;
    const login = await send('fill', {manual});
    if (!login || token !== generation || document.hidden) return;
    const [name, password] = login.split('\n');
    const stillValid = () => {
      const now = fields(pass);
      return now && now.pass === pass && now.user === user && !pass.value &&
        (!user || !user.value || user.value === name);
    };
    if (!password || !stillValid()) return;
    if (user && !user.value && name) put(user, name);
    // Input handlers can replace the form or change the password input type.
    if (!stillValid()) return;
    filled.add(pass);
    put(pass, password);
    if (manual && pass.isConnected) {
      const submit = [...(pass.form?.elements || [])].filter(el =>
        el.type === 'submit' && visible(el));
      (submit.length === 1 ? submit[0] : pass).focus();
    }
  }
  function save(form, manual = false) {
    const pair = fields(null, form);
    if (!pair || !pair.pass.value) {
      if (manual) send('missing');
      return;
    }
    if (!manual && !edited.has(pair.pass)) return;
    edited.delete(pair.pass);
    const login = (pair.user?.value || '') + '\n' + pair.pass.value;
    if (!login.includes('\0') && login.length <= 16384) send('save', {manual, login});
  }
  function clear() {
    generation++;
    for (const pass of filled) if (pass.value) put(pass, '');
    filled.clear();
  }
  window.addEventListener('pagehide', clear);
  window.addEventListener('click', e => {
    if (e.isTrusted && e.target instanceof HTMLInputElement) fill(e.target);
  }, true);
  window.addEventListener('keyup', e => {
    if (e.isTrusted && e.key === 'Tab' && e.target instanceof HTMLInputElement) fill(e.target);
  }, true);
  window.addEventListener('input', e => {
    if (!e.isTrusted || !(e.target instanceof HTMLInputElement) || e.target.type !== 'password') return;
    if (!edited.has(e.target)) send('edit');
    edited.add(e.target);
  }, true);
  window.addEventListener('submit', e => {
    if (e.isTrusted) save(e.target);
  }, true);
  globalThis.loginAction = op => {
    if (op === 'clear') clear();
    if (op === 'fill') fill(null, true);
    if (op === 'save') save(undefined, true);
  };
})();
