// SPDX-License-Identifier: GPL-3.0-or-later
// Async function body in the top frame's isolated world. Keep fetches in this profile.
const link = document.querySelector('link[rel~="manifest" i][href]');
if (!isSecureContext || !/^https?:$/.test(location.protocol))
  return {error: 'Web apps require HTTPS or a loopback address'};
if (!link || !link.getAttribute('href').trim()) return {error: 'No web app manifest on this page'};
const page = location.href;
const controller = new AbortController();
const timer = setTimeout(() => controller.abort(), 12000);
async function download(url, limit, credentials = 'same-origin') {
  if (!/^https?:$/.test(url.protocol) || url.username || url.password)
    throw Error('Invalid resource URL');
  const response = await fetch(url, {credentials, signal:controller.signal});
  if (!response.ok || !response.body) throw Error('Resource unavailable');
  const reader = response.body.getReader(), chunks = [];
  let size = 0;
  for (;;) {
    const {done, value} = await reader.read();
    if (done) break;
    if ((size += value.length) > limit) {
      reader.cancel();
      throw Error('Resource too large');
    }
    chunks.push(value);
  }
  return {base:response.url, blob:new Blob(chunks, {type:response.headers.get('Content-Type') || ''})};
}

async function icon(icons, base) {
  if (!Array.isArray(icons)) return '';
  const candidates = icons.filter(i => typeof i?.src === 'string' &&
    (!i.purpose || /\b(any|maskable)\b/.test(i.purpose)));
  const score = i => Math.abs((parseInt(i.sizes, 10) || 0) - 256);
  for (const candidate of candidates.sort((a,b) => score(a) - score(b)).slice(0,3)) {
    try {
      const {blob} = await download(new URL(candidate.src, base), 2 * 1024 * 1024);
      const bitmap = await createImageBitmap(blob, {resizeWidth:256, resizeHeight:256});
      const canvas = document.createElement('canvas');
      canvas.width = canvas.height = 256;
      canvas.getContext('2d').drawImage(bitmap, 0, 0, 256, 256);
      bitmap.close();
      return canvas.toDataURL('image/png').split(',')[1];
    } catch {} // A missing or blocked icon gets the system browser icon.
  }
  return '';
}

try {
  const {base, blob} = await download(new URL(link.href), 1024 * 1024,
    link.crossOrigin === 'use-credentials' ? 'include' : 'same-origin');
  if (base.length > 8192) return {error:'Manifest URL too long'};
  const m = JSON.parse(await blob.text());
  const clean = s => typeof s === 'string'
    ? s.replace(/[\p{Cc}\p{Bidi_Control}\p{Zl}\p{Zp}]/gu, ' ').trim() : '';
  const name = clean(m?.name) || clean(m?.short_name);
  if (!name) return {error:'Manifest needs a name or short_name'};
  const start = clean(m.start_url) ? new URL(m.start_url, base) : new URL(page);
  const scope = clean(m.scope) ? new URL(m.scope, base) : new URL('.', start);
  scope.search = scope.hash = '';
  const id = clean(m.id) ? new URL(m.id, start.origin + '/') : new URL(start);
  id.hash = '';
  for (const url of [start, scope, id]) {
    if (url.origin !== location.origin || url.username || url.password ||
        url.protocol !== location.protocol || url.href.length > 8192)
      return {error:'Web app start URL, scope and id must belong to this site'};
  }
  if (!start.pathname.startsWith(scope.pathname)) return {error:'Start URL outside app scope'};
  const display = ['browser','minimal-ui','standalone','fullscreen'].includes(m.display)
    ? m.display : 'browser';
  return {page, manifest_url:base, manifest_id:id.href, start_url:start.href, scope:scope.href,
    name:Array.from(name).slice(0,128).join(''), display, icon:withIcon ? await icon(m.icons, base) : ''};
} catch (err) {
  return {error:controller.signal.aborted ? 'Manifest request timed out' : 'Cannot fetch or parse web app manifest'};
} finally {
  clearTimeout(timer);
}
