// Herdr Master on the phone (v0.10): the cards that need you, answered as
// the desktop card's Submit would. Served only over Tailscale by the
// desktop app. Every piece of text from the app is set with textContent,
// never as HTML, since cards are written by agents.
'use strict';

(() => {
  const POLL_MS = 5000;
  const HIDDEN_POLL_MS = 60000;
  const TIMEOUT_MS = 10000;

  /** The last state from /api/state, or null before the first one. */
  let state = null;
  let lastJson = '';
  let pollTimer = 0;
  /** Each load gets a number; an answer to an older one is ignored. */
  let loadSeq = 0;
  /** A poll found news while the user was typing: shown at the next quiet poll. */
  let deferred = false;
  /** "state", "pairing" or "unpaired": what #main shows. */
  let view = '';
  /**
   * card/question -> {card, question, qtext, options: string[], text, at}:
   * picks and notes not sent yet. qtext is the question's text when the
   * draft was made: if master asks something else under the same id, the
   * draft is dropped rather than carried over. As on the desktop, nothing goes out until the card's Submit,
   * which sends every drafted question of the card as one batch. Kept in
   * localStorage, so a reload or a closed tab doesn't lose them.
   */
  const drafts = new Map();
  /**
   * card -> the request id of its Submit, kept until the desktop answers for
   * sure, so a resend after a timeout is recognized there as the same one.
   * Any change to the card's drafts makes it a new request.
   */
  const submitIds = new Map();
  const DRAFTS_KEY = 'herdr-master-drafts';
  let draftsWarned = false;

  function saveDrafts() {
    try {
      if (drafts.size) localStorage.setItem(DRAFTS_KEY, JSON.stringify([...drafts]));
      else localStorage.removeItem(DRAFTS_KEY);
    } catch {
      if (!draftsWarned) {
        draftsWarned = true;
        flash('This browser won\'t keep your picks if the page reloads (storage blocked). Submit before leaving.');
      }
    }
  }

  function loadDrafts() {
    drafts.clear();
    let raw = null;
    try { raw = localStorage.getItem(DRAFTS_KEY); } catch { return; }
    if (!raw) return;
    try {
      const saved = JSON.parse(raw);
      if (!Array.isArray(saved)) throw new Error('not a list');
      for (const entry of saved.slice(0, 200)) {
        if (!Array.isArray(entry) || typeof entry[0] !== 'string' || !entry[1] || typeof entry[1] !== 'object') continue;
        const d = entry[1];
        if (typeof d.card !== 'string' || typeof d.question !== 'string') continue;
        drafts.set(entry[0], {
          card: d.card,
          question: d.question,
          qtext: typeof d.qtext === 'string' ? d.qtext : '',
          options: Array.isArray(d.options) ? [...new Set(d.options.filter((x) => typeof x === 'string'))].slice(0, 50) : [],
          text: typeof d.text === 'string' ? d.text.slice(0, 4000) : '',
          at: typeof d.at === 'number' ? d.at : Date.now(),
        });
      }
    } catch {
      try { localStorage.setItem(`${DRAFTS_KEY}-unreadable`, raw); } catch { /* best effort */ }
      flash('Your saved picks couldn\'t be read, so they were set aside. Pick again.');
    }
  }

  // Another tab of this page changed the drafts: take its version.
  window.addEventListener('storage', (e) => {
    if (e.key !== DRAFTS_KEY) return;
    loadDrafts();
    render(false);
  });

  /** keys (card/question, "message", "prompt/<agent>") being sent */
  const busy = new Set();
  /** key -> message to show under it */
  const notes = new Map();
  /** agents whose Briefing is open */
  const openBriefings = new Set();
  /** The tab shown (v0.16): cards, team, tech or scout; kept for this tab of the browser. */
  let tab = 'cards';
  let savedTab = false;
  try { tab = sessionStorage.getItem('herdr-master-tab') || 'cards'; savedTab = !!sessionStorage.getItem('herdr-master-tab'); } catch { /* the default */ }
  let firstRender = true;
  /** Tech and Scout rows unfolded (kept across redraws). */
  const openRows = new Set();
  let messageDraft = '';
  let messageRid = '';

  // The pairing code arrives in the fragment once; keep it out of history
  // from the start, whatever happens next.
  const pairingCode = new URLSearchParams(location.hash.slice(1)).get('pair') || '';
  if (location.hash) history.replaceState(null, '', location.pathname + location.search);

  const $ = (id) => {
    const node = document.getElementById(id);
    if (!node) throw new Error(`missing #${id}`);
    return node;
  };

  /**
   * @param {string} tag
   * @param {Record<string, string|boolean>} [attrs]
   * @param {...(Node|string|null|undefined|false)} children
   */
  function el(tag, attrs = {}, ...children) {
    const node = document.createElement(tag);
    for (const [key, value] of Object.entries(attrs)) {
      if (key === 'text') node.textContent = String(value);
      else if (typeof value === 'boolean') { if (value) node.setAttribute(key, ''); }
      else node.setAttribute(key, value);
    }
    for (const child of children) {
      if (child === null || child === undefined || child === false) continue;
      node.append(child instanceof Node ? child : document.createTextNode(String(child)));
    }
    return node;
  }

  function requestId() {
    if (typeof crypto.randomUUID === 'function') return crypto.randomUUID();
    const bytes = crypto.getRandomValues(new Uint8Array(16));
    return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
  }

  /** Terminal text can carry bidi controls that reorder what's shown. */
  function plain(text) {
    return String(text || '').replace(/[‪-‮⁦-⁩‎‏]/g, '');
  }

  function banner(text) {
    const node = $('banner');
    node.textContent = text || '';
    node.hidden = !text;
  }

  let flashTimer = 0;
  /** A short message in the sticky header, so it's seen wherever the page is scrolled. */
  function flash(text) {
    const node = $('flash');
    node.textContent = text;
    node.hidden = !text;
    clearTimeout(flashTimer);
    if (text) flashTimer = window.setTimeout(() => { node.hidden = true; }, 8000);
  }

  function timeoutSignal() {
    if (typeof AbortSignal.timeout === 'function') return AbortSignal.timeout(TIMEOUT_MS);
    const controller = new AbortController();
    setTimeout(() => controller.abort(), TIMEOUT_MS);
    return controller.signal;
  }

  /**
   * POST JSON to the app; resolves to {status, data, sure}, never throws.
   * sure is false when no answer came: the request may or may not have
   * reached the desktop.
   */
  async function post(path, body) {
    let response;
    try {
      response = await fetch(path, {
        method: 'POST',
        credentials: 'same-origin',
        cache: 'no-store',
        signal: timeoutSignal(),
        headers: {
          'Content-Type': 'application/json',
          'X-Herdr-Master': '1',
          'X-CSRF-Token': (state && state.csrf) || '',
        },
        body: JSON.stringify(body),
      });
    } catch {
      return { status: 0, sure: false, data: { error: 'No answer from the desktop. It may or may not have arrived: look before sending again.' } };
    }
    let data = {};
    try {
      const parsed = await response.json();
      data = parsed && typeof parsed === 'object' ? parsed : { error: `HTTP ${response.status}` };
    } catch { data = { error: `HTTP ${response.status}` }; }
    if (response.status === 403 && /out of date/.test(String(data.error || ''))) reload();
    return { status: response.status, sure: true, data };
  }

  // --- pairing ---------------------------------------------------------

  function guessName() {
    const ua = navigator.userAgent;
    if (/iPhone/.test(ua)) return 'iPhone';
    if (/iPad/.test(ua)) return 'iPad';
    if (/Android/.test(ua)) return 'Android phone';
    return 'Phone';
  }

  function hideTabs() {
    $('tabbar').hidden = true;
    document.body.classList.remove('tabs');
  }

  function showPairing() {
    if (view === 'pairing') return;  // keep what the user typed
    view = 'pairing';
    hideTabs();
    $('summary').textContent = '';
    const name = el('input', { type: 'text', maxlength: '40', value: guessName(), 'aria-label': 'Name for this phone', autocomplete: 'off' });
    const error = el('div', { class: 'error', role: 'alert' });
    const button = el('button', { type: 'submit', class: 'primary', text: 'Pair this phone' });
    const form = el('form', { class: 'card' },
      el('h2', { text: 'Pair this phone' }),
      el('p', { class: 'muted', text: 'It can then see your cards and answer them. The desktop app lists it under 📱, where you can revoke it.' }),
      name, el('div', { class: 'row' }, button), error);
    form.addEventListener('submit', async (e) => {
      e.preventDefault();
      if (button.disabled) return;
      blurTyping();
      button.disabled = true;
      error.textContent = '';
      const { status, data } = await post('/api/pair', { code: pairingCode, name: name.value });
      if (status === 200) {
        await load();
        if (view !== 'state') {
          button.disabled = false;
          error.textContent = 'Paired, but this browser didn\'t keep the cookie (private mode, or cookies blocked). Allow cookies for this page and pair again.';
        }
        return;
      }
      button.disabled = false;
      error.textContent = data.error || `Pairing failed (HTTP ${status}).`;
    });
    $('main').replaceChildren(form);
  }

  function showUnpaired(message) {
    // No longer paired (revoked, or forgotten): unsent notes don't stay behind.
    drafts.clear();
    submitIds.clear();
    saveDrafts();
    view = 'unpaired';
    hideTabs();
    state = null;
    lastJson = '';
    $('summary').textContent = '';
    $('main').replaceChildren(el('div', { class: 'card' },
      el('h2', { text: 'Not paired' }),
      el('p', { text: message || 'On the desktop: Herdr Master → 📱 → Pair a phone, then scan the code with this phone.' }),
      el('p', { class: 'muted small', text: 'Then reload this page.' })));
  }

  // --- loading ---------------------------------------------------------

  function schedule() {
    clearTimeout(pollTimer);
    if (view === 'pairing' || view === 'unpaired') return;
    if (document.visibilityState === 'visible') pollTimer = window.setTimeout(load, POLL_MS);
    // In the background only to catch reminders (v0.18), and only if the
    // user turned notifications on; the browser may slow or stop it.
    else if (notificationsOn()) pollTimer = window.setTimeout(load, HIDDEN_POLL_MS);
  }

  /** Reads the state again now, whatever poll is under way. */
  function reload() {
    lastJson = '';
    return load();
  }

  async function load() {
    const seq = ++loadSeq;
    const current = () => seq === loadSeq;
    let response;
    try {
      response = await fetch('/api/state', { credentials: 'same-origin', cache: 'no-store', signal: timeoutSignal() });
    } catch {
      if (!current()) return;
      banner('The dashboard can\'t be reached: is it running on the desktop, and this phone on the tailnet?');
      schedule();
      return;
    }
    let data = {};
    try { data = await response.json(); } catch { data = {}; }
    if (!current()) return;  // a newer load has the last word
    if (response.status === 401) {
      // Not paired: no polling until the user does something.
      clearTimeout(pollTimer);
      banner('');
      if (pairingCode && view !== 'state') showPairing();
      else showUnpaired(data.error);
      return;
    }
    if (!response.ok) {
      banner(data.error || `The dashboard answered HTTP ${response.status}.`);
      schedule();
      return;
    }
    banner('');
    state = data;
    maybeNotify();
    const fresh = view !== 'state';  // just paired, or back: draw it at once
    view = 'state';
    const json = JSON.stringify({ ...data, now: '', csrf: '' });
    if (json !== lastJson || deferred || fresh) {
      lastJson = json;
      render(fresh);
    }
    schedule();
  }

  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState === 'visible') { if (view === 'state' || view === '') load(); }
    else schedule();
  });

  // --- confirm sheet ---------------------------------------------------

  let confirmAction = null;
  let confirmSeq = 0;
  let confirmReturn = null;
  /** A selector to focus once the sheet is closed and the page redrawn. */
  let focusAfter = '';

  function openConfirm({ title, what, body, ok, danger, onOk }) {
    confirmSeq += 1;
    confirmReturn = document.activeElement;
    $('confirm-title').textContent = title;
    $('confirm-what').textContent = what;
    const pre = $('confirm-body');
    pre.textContent = plain(body);
    pre.hidden = !body;
    const okButton = $('confirm-ok');
    okButton.textContent = ok;
    okButton.className = danger ? 'danger' : 'primary';
    okButton.disabled = false;
    $('confirm-cancel').disabled = false;
    confirmAction = onOk;
    $('main').inert = true;
    $('top').inert = true;
    $('tabbar').inert = true;
    $('confirm').hidden = false;
    $('confirm-cancel').focus();
  }

  function closeConfirm(seq = confirmSeq) {
    if (seq !== confirmSeq) return;  // a newer sheet is open: leave it
    $('confirm').hidden = true;
    $('main').inert = false;
    $('top').inert = false;
    $('tabbar').inert = false;
    confirmAction = null;
    // A redraw replaces the page: give the focus back only when there's none.
    if (!deferred && confirmReturn && document.contains(confirmReturn)) confirmReturn.focus();
    confirmReturn = null;
    if (deferred) render(true);
    // A decision's row gets the focus back after the redraw (v0.19).
    if (focusAfter) {
      const target = document.querySelector(focusAfter);
      focusAfter = '';
      if (target) target.focus();
    }
  }

  /** Once OK is pressed the request is on its way: Cancel can't take it back. */
  const sending = () => $('confirm-ok').disabled;
  $('confirm-cancel').addEventListener('click', () => { if (!sending()) closeConfirm(); });
  $('confirm').addEventListener('click', (e) => { if (e.target === $('confirm') && !sending()) closeConfirm(); });
  document.addEventListener('keydown', (e) => { if (e.key === 'Escape' && !$('confirm').hidden && !sending()) closeConfirm(); });
  $('confirm-ok').addEventListener('click', async () => {
    const action = confirmAction;
    if (!action) return;
    const seq = confirmSeq;
    confirmAction = null;  // one press, one request
    $('confirm-ok').disabled = true;
    $('confirm-cancel').disabled = true;
    $('confirm-ok').textContent = 'Sending…';
    try {
      await action();
    } finally {
      closeConfirm(seq);
    }
  });

  // --- answering -------------------------------------------------------

  function blurTyping() {
    const a = document.activeElement;
    if (a && a instanceof HTMLElement && $('main').contains(a)) a.blur();
  }

  /** The card's open questions that have something drafted. */
  function drafted(card) {
    return card.questions.filter((q) => {
      if (q.state) return false;
      const d = drafts.get(`${card.agent}/${q.id}`);
      return !!d && (d.options.length > 0 || d.text.trim() !== '');
    });
  }

  /** Redraws one card in place (a poll's full redraw may be waiting while the user types). */
  function redrawCard(agent) {
    const old = document.querySelector(`article[data-agent="${CSS.escape(agent)}"]`);
    const fresh = state && (state.cards || []).find((c) => c.agent === agent);
    if (!old || !fresh) return;
    const a = document.activeElement;
    if (a && old.contains(a) && (a.tagName === 'TEXTAREA' || a.tagName === 'INPUT')) return;
    old.replaceWith(cardView(fresh, true));
  }

  /** A changed draft makes a new request: the card's id and its one-question ids (Decide tab). */
  function forgetRequestIds(agent) {
    for (const k of [...submitIds.keys()]) if (k === agent || k.startsWith(`${agent}#`)) submitIds.delete(k);
  }

  /** Submit: every drafted question of the card, as one batch to master. */
  async function submitCard(agent, only) {
    const key = `card/${agent}`;
    if (busy.has(key) || !state) return;
    // The card as the page knows it now, not as it was when last drawn.
    const card = (state.cards || []).find((c) => c.agent === agent);
    if (!card) return;
    blurTyping();
    // From the Decide tab: only the question shown there (the card's other drafts stay).
    const questions = drafted(card).filter((q) => !only || q.id === only);
    if (!questions.length) return;
    const rid = only ? `${card.agent}#${only}` : card.agent;
    // What is sent, as it is now; drafts changed meanwhile are kept.
    const sent = questions.map((q) => {
      const d = drafts.get(`${card.agent}/${q.id}`);
      return {
        question: q.id,
        options: [...d.options],
        labels: d.options.map((id) => (q.options.find((o) => o.id === id) || { label: '' }).label),
        text: d.text,
      };
    });
    if (!submitIds.get(rid)) submitIds.set(rid, requestId());
    busy.add(key);
    const noteKey = only ? `${key}/${only}` : key;
    notes.delete(noteKey);
    render(true);
    try {
      const { status, data, sure } = await post('/api/submit', { card: card.agent, answers: sent, requestId: submitIds.get(rid) });
      if (sure) submitIds.delete(rid);
      if (status === 200) {
        for (const a of sent) {
          const k = `${card.agent}/${a.question}`;
          const d = drafts.get(k);
          if (d && d.text === a.text && d.options.join(',') === a.options.join(',')) drafts.delete(k);
        }
        saveDrafts();
        flash(`Submitted to master: ${card.title} (${sent.length} ${sent.length === 1 ? 'answer' : 'answers'})`);
      } else {
        const message = String(data.error || `Not sent (HTTP ${status}).`);
        notes.set(noteKey, message);
        flash(`${card.title}: ${message}`);
      }
    } finally {
      // Whatever happened, the card is unlocked.
      busy.delete(key);
    }
    await reload();
    render(false);  // the flash says how it went; don't pull a keyboard away
    redrawCard(card.agent);  // ...but this card shows its result even then
    for (const fn of decisionButtons.get(card.agent) || []) fn();  // and so does its inbox row
  }

  async function sendMessage() {
    const text = messageDraft;
    if (busy.has('message') || !text.trim()) return;
    blurTyping();
    if (!messageRid) messageRid = requestId();
    busy.add('message');
    notes.delete('message');
    render(true);
    const { status, data, sure } = await post('/api/message', { text, requestId: messageRid });
    busy.delete('message');
    if (sure) messageRid = '';
    if (status === 200) {
      // Only what was sent is cleared; anything typed meanwhile stays.
      if (messageDraft === text) messageDraft = '';
      notes.set('message', 'Queued for master.');
      flash('Message queued for master.');
    } else {
      const message = data.error || `Not sent (HTTP ${status}).`;
      notes.set('message', message);
      flash(message);
    }
    render(false);
  }

  function askPrompt(card, approve) {
    const p = card.prompt;
    const key = `prompt/${card.agent}/${p.fingerprint}`;
    const shown = [p.title, p.body, p.question].filter(Boolean).join('\n\n');
    openConfirm({
      title: approve ? `Approve for ${card.title}?` : `Deny for ${card.title}?`,
      what: approve
        ? 'Presses 1 (the dialog\'s plain "Yes") in its terminal, for exactly what\'s below. The desktop reads the screen again first and sends nothing if it changed.'
        : 'Presses Esc in its terminal: Claude cancels and asks what to do instead.',
      body: shown,
      ok: approve ? 'Approve' : 'Deny',
      danger: !approve,
      onOk: async () => {
        busy.add(key);
        notes.delete(key);
        const { status, data } = await post('/api/prompt', {
          agent: card.agent, fingerprint: p.fingerprint, action: approve ? 'approve' : 'deny', requestId: requestId(),
        });
        busy.delete(key);
        const message = status === 202 ? 'Sent to the desktop: it checks the prompt again, then presses the key.'
          : (data.error || `Not sent (HTTP ${status}).`);
        notes.set(key, message);
        flash(`${card.title}: ${message}`);
        await reload();
      },
    });
  }

  function forgetPhone() {
    openConfirm({
      title: 'Forget this phone?',
      what: 'It can\'t see or answer anything until it\'s paired again from the desktop.',
      ok: 'Forget', danger: true,
      onOk: async () => {
        const { status, data } = await post('/api/unpair', { requestId: requestId() });
        if (status === 200) {
          clearTimeout(pollTimer);
          loadSeq += 1;  // a poll under way mustn't redraw the old state
          drafts.clear();
          submitIds.clear();
          saveDrafts();
          messageDraft = '';
          showUnpaired('This phone is forgotten.');
        } else {
          flash(data.error || `Not done (HTTP ${status}).`);
        }
      },
    });
  }

  // --- rendering -------------------------------------------------------

  /** True while the user types in the page: a poll's redraw would lose the caret. */
  function typing() {
    const a = document.activeElement;
    return !!a && (a.tagName === 'TEXTAREA' || a.tagName === 'INPUT') && $('main').contains(a);
  }

  function needsYou(card) {
    return card.state === 'needs_you' || card.questions.some((q) => q.state === '');
  }

  function questionView(card, q, changed) {
    const key = `${card.agent}/${q.id}`;
    const labelId = `q-${card.agent}-${q.id}`.replace(/[^A-Za-z0-9_-]/g, '_');
    const wrap = el('div', { class: 'question' }, el('p', { id: labelId, text: plain(q.text) }));
    if (q.state) {
      wrap.append(el('div', { class: 'sent', text: q.state === 'pending' ? `Sent, waiting for delivery: ${q.summary}` : `Sent, waiting for master: ${q.summary}` }));
      return wrap;
    }
    const draft = drafts.get(key) || { card: card.agent, question: q.id, qtext: q.text, options: [], text: '', at: Date.now() };
    const save = () => {
      draft.at = Date.now();
      if (draft.options.length || draft.text.trim()) drafts.set(key, draft); else drafts.delete(key);
      forgetRequestIds(card.agent);  // a different batch is a new request
      notes.delete(`card/${card.agent}`);  // the last error was about the old picks
      saveDrafts();
    };
    const multi = q.kind === 'multi';
    const locked = busy.has(`card/${card.agent}`);
    if (q.kind !== 'text' && q.options.length) {
      const list = el('div', { class: 'options', role: 'group', 'aria-labelledby': labelId });
      const buttons = [];
      for (const option of q.options) {
        const button = el('button', { type: 'button', class: 'option', 'aria-pressed': draft.options.includes(option.id) ? 'true' : 'false' },
          plain(option.label), option.recommended ? el('span', { class: 'rec', text: 'recommended' }) : null);
        button.addEventListener('click', () => {
          if (multi) {
            draft.options = draft.options.includes(option.id)
              ? draft.options.filter((id) => id !== option.id) : [...draft.options, option.id];
          } else {
            // Another option replaces the pick; the same one again takes it back.
            draft.options = draft.options[0] === option.id ? [] : [option.id];
          }
          save();
          // In place, so the focus stays on this button.
          q.options.forEach((o, i) => buttons[i].setAttribute('aria-pressed', draft.options.includes(o.id) ? 'true' : 'false'));
          changed();
        });
        button.disabled = locked;
        buttons.push(button);
        list.append(button);
      }
      wrap.append(list);
    }
    if (q.kind === 'text' || q.allowText) {
      const area = el('textarea', { 'aria-label': q.kind === 'text' ? 'Your answer' : 'A note (optional)',
        placeholder: q.kind === 'text' ? 'Your answer' : 'A note (optional)', maxlength: '4000' });
      area.value = draft.text;
      area.disabled = locked;
      area.addEventListener('input', () => { draft.text = area.value; save(); changed(); });
      wrap.append(area);
    }
    return wrap;
  }

  function promptView(card) {
    const p = card.prompt;
    const box = el('div', { class: 'question' });
    if (p.hidden) {
      box.append(el('p', { class: 'muted', text: 'Waiting at a permission prompt. Approve / Deny from the phone is off; answer it at the desk.' }));
      return box;
    }
    if (p.found !== true) {
      if (p.result && !p.error) {
        // Just answered: the screen hasn't been read again yet.
        box.append(el('p', { class: 'muted', role: 'status', text: p.result }));
        box.append(el('p', { class: 'muted small', text: 'Waiting for its screen to update…' }));
      } else {
        box.append(el('p', { class: 'muted', text: p.error || 'Waiting at a prompt the app can\'t answer; answer it at the desk.' }));
      }
      return box;
    }
    const key = `prompt/${card.agent}/${p.fingerprint}`;
    box.append(el('p', { text: plain(p.title) || 'Permission prompt' }));
    if (p.body) box.append(el('pre', { text: plain(p.body) }));
    if (p.question) box.append(el('div', { text: plain(p.question) }));
    const approve = el('button', { type: 'button', class: 'primary', text: 'Approve…' });
    const deny = el('button', { type: 'button', class: 'danger', text: 'Deny…' });
    approve.disabled = deny.disabled = p.busy === true || busy.has(key);
    approve.addEventListener('click', () => askPrompt(card, true));
    deny.addEventListener('click', () => askPrompt(card, false));
    box.append(el('div', { class: 'row' }, approve, deny));
    if (p.busy === true) box.append(el('div', { class: 'muted', text: 'Checking the prompt…' }));
    const note = p.result || notes.get(key);
    if (note) box.append(el('div', { class: 'muted small', role: 'status', text: note }));
    return box;
  }

  /** "🛠 Internal Tools Engineer · Operations": the agent's role in the team. */
  function roleLine(role) {
    return [role.emoji, plain(role.title)].filter(Boolean).join(' ') + (role.dept ? ` · ${plain(role.dept)}` : '');
  }

  const TEAM_STATUS = { working: 'working', blocked: 'blocked', done: 'done', idle: 'idle', stopped: 'not running', open: 'open position' };

  /** The team (v0.13): roles by department; open positions greyed. */
  function teamView(depts) {
    const staffed = depts.reduce((n, d) => n + d.roles.filter((r) => r.agent).length, 0);
    const total = depts.reduce((n, d) => n + d.roles.length, 0);
    return el('div', { class: 'card team' }, el('div', { class: 'muted', text: `${staffed} of ${total} roles staffed` }),
      ...depts.map((d) => el('div', { class: 'dept' }, el('h4', { text: plain(d.dept) }),
        ...d.roles.map((r) => el('div', { class: `role-row${r.agent ? '' : ' open'}` },
          el('span', { class: 'emoji', 'aria-hidden': 'true', text: r.emoji || '•' }),
          el('span', { class: 'role-title', text: plain(r.title) }),
          el('span', { class: 'role-agent muted small' },
            r.agent ? el('span', { class: `dot ${String(r.status).replace(/[^a-z]/g, '')}`, 'aria-hidden': 'true' }) : null,
            r.agent ? `${plain(r.agent)} · ${TEAM_STATUS[r.status] || 'status unknown'}` : 'open position'))))));
  }

  // --- reminders as notifications (v0.18) ------------------------------
  // The desktop's reminder script writes its last notice; a new one becomes
  // a notification here, through this page's own service worker (Android's
  // Chrome needs one), never through an outside push service.

  const REMINDER_SEEN = 'herdr-master-reminder-seen';
  let lastReminder = '';  // also kept here: localStorage may be blocked
  const canNotify = () => 'Notification' in window && window.isSecureContext;
  const notificationsOn = () => canNotify() && Notification.permission === 'granted';

  async function registerWorker() {
    if (!('serviceWorker' in navigator)) return null;
    try {
      await navigator.serviceWorker.register('/sw.js');
      // Ready means active: showNotification needs an active worker.
      return await navigator.serviceWorker.ready;
    } catch (e) {
      flash(`Notifications can't be set up in this browser (${e && e.message ? e.message : 'the service worker was refused'}).`);
      return null;
    }
  }

  async function enableNotifications() {
    if (!canNotify()) return;
    let answer = 'default';
    try { answer = await Notification.requestPermission(); } catch { answer = Notification.permission; }
    if (answer === 'granted') {
      // A refused worker has said why (registerWorker flashes it); no success claimed over it.
      if ('serviceWorker' in navigator && !(await registerWorker())) { render(false); return; }
      flash('Reminders will show as notifications on this phone while this page is open.');
      maybeNotify();  // a fresh reminder that arrived before the tap
    } else if (answer === 'denied') {
      flash('Notifications are blocked for this page; they can be allowed again in the browser\'s site settings.');
    } else {
      flash('No answer from the browser; tap again to allow notifications.');
    }
    render(false);  // a draft being typed keeps its keyboard
  }

  async function maybeNotify() {
    const r = state && state.reminder;
    if (!r || typeof r.id !== 'string' || !r.id || !notificationsOn()) return;
    let seen = '';
    try { seen = localStorage.getItem(REMINDER_SEEN) || ''; } catch { /* lastReminder still holds it */ }
    if (r.id === seen || r.id === lastReminder) return;
    // Only a fresh one: an old notice found on opening the page isn't news.
    // Measured on the desktop's clock, so a phone's clock being off doesn't matter.
    const now = Date.parse(state.now);
    const age = (Number.isNaN(now) ? Date.now() : now) - Date.parse(r.at);
    lastReminder = r.id;
    try { localStorage.setItem(REMINDER_SEEN, r.id); } catch { /* lastReminder is enough for this page */ }
    if (!(age >= -60000 && age < 15 * 60000)) return;
    const title = plain(r.title) || 'Herdr Master';
    // One tag per reminder: several open tabs showing the same one collapse quietly.
    const options = { body: plain(r.body), tag: `herdr-master-reminder-${r.id}`, renotify: false };
    if ('serviceWorker' in navigator) {
      try {
        const reg = await registerWorker();
        if (reg) { await reg.showNotification(title, options); return; }
      } catch { /* said below */ }
      flash(`Reminder: ${title}`);  // Android can't show one without the worker
      return;
    }
    try { new Notification(title, options); } catch { flash(`Reminder: ${title}`); }
  }

  function notifyBox() {
    if ('Notification' in window && !window.isSecureContext) {
      return el('p', { class: 'muted small', text: 'Notifications need the https address of this page (the Tailscale one, port 8443); reminders show on the desktop meanwhile.' });
    }
    if (!canNotify()) return el('p', { class: 'muted small', text: 'This browser can\'t show notifications from this page; reminders show on the desktop.' });
    if (Notification.permission === 'granted') {
      return el('p', { class: 'muted small', text: 'Reminders also show as notifications here while this page is open (in the background too, as long as the browser keeps it running). Nothing goes through an outside push service.' });
    }
    if (Notification.permission === 'denied') {
      return el('p', { class: 'muted small', text: 'Notifications are blocked for this page; allow them in the browser\'s site settings to get reminders here.' });
    }
    const button = el('button', { type: 'button', text: 'Notify me on this phone' });
    button.addEventListener('click', enableNotifications);
    return el('div', { class: 'row' }, button);
  }

  // --- decisions (v0.18) -------------------------------------------------

  const PRIORITY = { blocker: 'Blocker', high: 'High', low: 'Low' };

  function ageText(at) {
    const t = Date.parse(at);
    if (!at || Number.isNaN(t)) return 'time unknown';
    const m = Math.floor(Math.max(0, Date.now() - t) / 60000);
    if (m < 2) return 'just now';
    if (m < 60) return `${m} min ago`;
    const h = Math.floor(m / 60);
    if (h < 48) return `${h} ${h === 1 ? 'hour' : 'hours'} ago`;
    return `${Math.floor(h / 24)} days ago`;
  }

  /** Switches to a tab with that row unfolded, and scrolls to it. */
  function showRow(tabId, key) {
    openRows.add(key);
    // A country filter could hide it: shown whatever the filter.
    if (tabId === 'scout' && scoutCountries.length) {
      scoutCountries = [];
      try { sessionStorage.setItem('herdr-master-countries', '[]'); } catch { /* not kept */ }
    }
    tab = tabId;
    try { sessionStorage.setItem('herdr-master-tab', tab); } catch { /* not kept */ }
    render(true);
    const row = document.querySelector(`details[data-key="${CSS.escape(key)}"]`);
    if (row) row.scrollIntoView({ block: 'start' }); else scrollTo(0, 0);
  }

  // Each drawn inbox row's Send updater, by card, so a send's end shows even
  // while a redraw waits on the user's typing.
  const decisionButtons = new Map();

  /** One question of a decision: the card's own question, draft and a Send for it alone. */
  function decisionQuestion(card, q) {
    const key = `card/${card.agent}`;
    const noteKey = `${key}/${q.id}`;  // a failed send is said under its own question
    const submit = el('button', { type: 'button', class: 'primary' });
    const update = () => {
      const ready = drafted(card).some((x) => x.id === q.id);
      submit.textContent = busy.has(key) ? 'Submitting…' : 'Send this answer';
      submit.disabled = busy.has(key) || !ready;
    };
    const view = questionView(card, q, update);
    update();
    if (!decisionButtons.has(card.agent)) decisionButtons.set(card.agent, []);
    decisionButtons.get(card.agent).push(update);
    submit.addEventListener('click', () => submitCard(card.agent, q.id));
    return [view, el('div', { class: 'submit' }, el('div', { class: 'row' }, submit),
      notes.has(noteKey) ? el('div', { class: 'error', role: 'alert', text: notes.get(noteKey) }) : null)];
  }

  /** One decision: a question, a group of questions, a Tech request or a Scout deadline. */
  function decisionNode(d) {
    const cards = state.cards || [];
    const node = el('article', { class: `card decision ${['blocker', 'high', 'low'].includes(d.priority) ? d.priority : ''}${d.snoozed ? ' snoozed' : ''}` });
    const idle = Array.isArray(d.idleAgents) ? d.idleAgents.filter((a) => typeof a === 'string') : [];
    node.append(el('div', { class: 'meta' },
      Object.hasOwn(PRIORITY, d.priority) ? el('span', { class: `tag ${d.priority}`, text: PRIORITY[d.priority] }) : null,
      el('span', { class: 'who', text: [plain(d.emoji), plain(d.label) || plain(d.agent)].filter(Boolean).join(' ') + (d.kind === 'tech' ? ` · Tech ${plain(d.id)}` : d.kind === 'scout' ? ` · Scout ${plain(d.id)}` : '') }),
      el('span', { text: d.kind === 'scout' ? (d.daysLeft === 0 ? 'deadline today' : d.daysLeft === 1 ? 'deadline tomorrow' : `deadline in ${d.daysLeft} days`) : `asked ${ageText(d.askedAt)}` }),
      idle.length ? el('span', { class: 'idle', text: `${idle.length} idle: ${idle.map(plain).join(', ')}` }) : null,
      d.snoozed ? el('span', { class: 'tag', text: d.snoozed.mode === 'change' ? 'snoozed until it changes' : 'snoozed' }) : null));
    // A card question shows its own text and marks the recommended option below.
    const own = d.kind === 'question' && (state.cards || []).some((c) => c.agent === d.card && c.questions.some((x) => x.id === d.questionId));
    if (!own) node.append(el('p', { class: `decision-text${d.kind === 'group' ? ' group-title' : ''}`, text: plain(d.text) }));
    if (d.blocks) node.append(el('div', { class: 'muted small', text: `Blocks: ${plain(d.blocks)}` }));
    if (d.recommended && !own) node.append(el('div', { class: 'small rec-line', text: `Recommended: ${plain(d.recommended)}` }));
    if (d.kind === 'question') {
      const card = cards.find((c) => c.agent === d.card);
      const q = card && card.questions.find((x) => x.id === d.questionId);
      if (card && q && !q.state) node.append(...decisionQuestion(card, q));
      else if (card && q) node.append(questionView(card, q, () => {}));
    } else if (d.kind === 'group') {
      // One decision of several questions: opened, each is answered on its own.
      const card = cards.find((c) => c.agent === d.card);
      const ids = Array.isArray(d.questionIds) ? d.questionIds : [];
      const qs = card ? ids.map((id) => card.questions.find((x) => x.id === id)).filter(Boolean) : [];
      const open = qs.filter((q) => !q.state).length;
      if (!qs.length) {
        node.append(el('p', { class: 'muted small', text: 'Its card can\'t be read right now; it\'s in Cards once it can.' }));
      } else {
        const fold = el('details', { class: 'group', 'data-key': d.key });
        fold.open = openRows.has(d.key);
        fold.addEventListener('toggle', () => { if (fold.open) openRows.add(d.key); else openRows.delete(d.key); });
        fold.append(el('summary', { 'aria-label': `${open === 1 ? 'Answer the question' : `Answer the ${open} questions`}: ${plain(d.text)}`,
          text: open === 1 ? 'Answer the question' : `Answer the ${open} questions` }));
        for (const q of qs) {
          const part = el('div', { class: 'group-question' });
          if (!q.state) part.append(...decisionQuestion(card, q));
          else part.append(questionView(card, q, () => {}));
          fold.append(part);
        }
        node.append(fold);
      }
    } else if (d.kind === 'tech' && Array.isArray(state.tech) && state.tech.some((r) => r.id === d.id)) {
      const open = el('button', { type: 'button', text: canDecide() ? 'Read and decide in Tech' : 'Read it in Tech' });
      open.addEventListener('click', () => showRow('tech', `tech/${d.id}`));
      node.append(el('div', { class: 'row' }, open));
      if (!canDecide()) node.append(el('p', { class: 'muted small', text: 'Decided at the desk (Tech, Ctrl+E).' }));
    } else if (d.kind === 'scout' && Array.isArray(state.scout) && state.scout.some((o) => o.id === d.id)) {
      const open = el('button', { type: 'button', text: canDecide() ? 'Read and triage in Scout' : 'Read it in Scout' });
      open.addEventListener('click', () => showRow('scout', `scout/${d.id}`));
      node.append(el('div', { class: 'row' }, open));
      if (!canDecide()) node.append(el('p', { class: 'muted small', text: 'Triaged at the desk (Scout, Ctrl+O).' }));
    }
    return node;
  }

  /** The inbox: the top 5 (the desktop's order), then the rest folded under "Later". */
  function decisionsView(items) {
    decisionButtons.clear();
    const out = [notifyBox()];
    const top = items.filter((d) => d.top);
    // One per agent in the top: its agent's other decisions fold under it
    // ("+N more from …"); Later holds the rest, so nothing shows twice.
    const topAgents = new Set(top.map((d) => d.agent).filter(Boolean));
    const later = items.filter((d) => !d.top && !(d.agent && topAgents.has(d.agent)));
    if (!items.length) {
      out.push(el('p', { class: 'muted', text: 'Nothing waits on you. Card questions, Tech requests and Scout deadlines within 14 days show here.' }));
      return out;
    }
    if (!top.length) out.push(el('p', { class: 'muted', text: 'Nothing pressing: what\'s left is low or snoozed, under Later.' }));
    for (const d of top) {
      const node = decisionNode(d);
      const others = items.filter((x) => !x.top && d.agent && x.agent === d.agent);
      if (others.length) {
        const key = `decisions/more/${d.agent}`;
        const fold = el('details', { class: 'more', 'data-key': key });
        fold.open = openRows.has(key);
        fold.addEventListener('toggle', () => { if (fold.open) openRows.add(key); else openRows.delete(key); });
        const blockers = others.filter((x) => x.priority === 'blocker').length;
        fold.append(el('summary', { text: `+${others.length} more from ${plain(d.label || d.agent)}${blockers ? ` · ${blockers} ${blockers === 1 ? 'blocker' : 'blockers'}` : ''}` }));
        for (const x of others) fold.append(decisionNode(x));
        node.append(fold);
      }
      out.push(node);
    }
    if (later.length) {
      const fold = el('details', { class: 'later', 'data-key': 'decisions/later' });
      fold.open = openRows.has('decisions/later');
      fold.addEventListener('toggle', () => { if (fold.open) openRows.add('decisions/later'); else openRows.delete('decisions/later'); });
      const blockers = later.filter((d) => d.priority === 'blocker').length;
      fold.append(el('summary', { text: `Later (${later.length})${blockers ? ` · ${blockers} ${blockers === 1 ? 'blocker' : 'blockers'}` : ''}` }),
        el('p', { class: 'muted small', text: 'Less pressing, low and snoozed ones from agents not in the top: not counted or reminded. A blocker here is told once it is in the top 5. An agent in the top shows its others under "+N more".' }));
      for (const d of later) fold.append(decisionNode(d));
      out.push(fold);
    }
    return out;
  }

  // --- links (v0.18) -----------------------------------------------------

  const healthDot = (up) => el('span', { class: `dot health ${up === 'up' ? 'up' : up === 'down' ? 'down' : 'unknown'}`, 'aria-hidden': 'true' });
  const healthText = (up) => (up === 'up' ? 'up' : up === 'down' ? 'down' : 'not checked yet');
  const webUrl = (u) => typeof u === 'string' && /^https?:\/\//i.test(u);

  function linkRow(up, label, href, extra) {
    return el('div', { class: 'link-row' }, healthDot(up),
      el('div', { class: 'link-body' },
        webUrl(href) ? el('a', { class: 'link', href, target: '_blank', rel: 'noopener noreferrer', text: `${label} ↗` }) : el('span', { class: 'link-label', text: label }),
        el('div', { class: 'muted small', text: [webUrl(href) ? href : '', extra, healthText(up)].filter(Boolean).join(' · ') })));
  }

  function linksView(links) {
    const services = Array.isArray(links.services) ? links.services : [];
    const reachable = services.filter((s) => (s.tailnetUrl && !s.tcpOnly && s.http !== false) || s.servedUrl);
    const local = services.filter((s) => !reachable.includes(s));
    const name = (s) => [plain(s.name), plain(s.project)].filter(Boolean).join(' · ');
    const out = [problemsView(links.problems)];
    out.push(el('h3', { text: 'Open from this phone' }));
    if (!reachable.length) out.push(el('p', { class: 'muted small', text: 'Nothing on the laptop is reachable over the tailnet right now.' }));
    for (const s of reachable) {
      if (s.servedUrl) out.push(linkRow(s.servedUp, name(s), s.servedUrl, 'served by Tailscale'));
      if (s.tailnetUrl && !s.tcpOnly && s.http !== false) out.push(linkRow(s.tailnetUp, name(s), s.tailnetUrl, `port ${s.port}`));
    }
    out.push(el('h3', { text: 'Only on the laptop' }));
    if (!local.length) out.push(el('p', { class: 'muted small', text: 'None.' }));
    for (const s of local) out.push(linkRow(s.up, name(s), '', s.port ? `port ${s.port}` : ''));
    const saved = Array.isArray(links.saved) ? links.saved : [];
    out.push(el('h3', { text: 'Saved links' }));
    if (!saved.length) out.push(el('p', { class: 'muted small', text: 'None yet: add them in the desktop app (Links, Ctrl+I).' }));
    // A link to the laptop's own loopback would open the phone's: shown, not linked.
    const loopback = (u) => { try { return /^(127\.|0\.0\.0\.0$|\[::1\]$|(.*\.)?localhost\.?$)/.test(new URL(u).hostname); } catch { return false; } };
    for (const l of saved) {
      const extra = [plain(l.group), plain(l.note)].filter(Boolean).join(' · ');
      out.push(loopback(l.url) ? linkRow(l.up, plain(l.label), '', [plain(l.url), extra, 'opens on the laptop only'].filter(Boolean).join(' · '))
        : linkRow(l.up, plain(l.label), l.url, extra));
    }
    const peers = Array.isArray(links.peers) ? links.peers : [];
    if (peers.length) {
      out.push(el('h3', { text: 'Devices on the tailnet' }));
      for (const p of peers) {
        out.push(el('div', { class: 'link-row' }, healthDot(p.online ? 'up' : 'down'),
          el('div', { class: 'link-body' }, el('span', { class: 'link-label', text: plain(p.name) + (p.self ? ' (the laptop)' : '') }),
            el('div', { class: 'muted small', text: [plain(p.os), p.online ? 'online' : 'offline'].filter(Boolean).join(' · ') }))));
      }
    }
    out.push(el('p', { class: 'muted small', text: links.checkedAt ? `Checked at ${plain(links.checkedAt)} on the laptop; again every minute while this page is open.` : 'Being checked on the laptop…' }));
    return out;
  }

  /** A row that unfolds on tap; stays as it was across redraws. */
  function rowItem(key, summaryParts, bodyParts) {
    const details = el('details', { class: 'row-item', 'data-key': key },
      el('summary', {}, el('span', { class: 'chev', 'aria-hidden': 'true', text: '▾' }), ...summaryParts), ...bodyParts);
    details.open = openRows.has(key);
    details.addEventListener('toggle', () => { if (details.open) openRows.add(key); else openRows.delete(key); });
    return details;
  }

  function field(title, text) {
    return text ? el('div', { class: 'field' }, el('h4', { text: title }), el('p', { text: plain(text) })) : null;
  }

  /** Web links only (agents write them): opened by the phone's browser, without telling the site where from. */
  function links(list, official, more) {
    const out = [];
    if (more > 0) out.push(el('p', { class: 'muted small', text: `+${more} more evidence (paths or notes) on the desktop.` }));
    if (official) out.push(el('a', { class: 'link', href: official, target: '_blank', rel: 'noopener noreferrer', text: `Official page ↗ ${official}` }));
    for (const href of list || []) {
      if (/^https?:\/\//i.test(href)) out.push(el('a', { class: 'link', href, target: '_blank', rel: 'noopener noreferrer', text: `↗ ${href}` }));
    }
    return out;
  }

  const TECH_STATUS = { proposed: 'proposed', 'needs-info': 'you asked for more' };

  // --- deciding Tech and Scout (v0.19, opt-in on the desktop) -----------

  /** On only when the desktop's "Approve / Decline Tech … and triage Scout" switch is. */
  const canDecide = () => !!(state && state.scope && state.scope.decide === true);
  const DECIDE = {
    tech: [['approve', 'Approve', 'primary'], ['decline', 'Decline', 'danger']],
    scout: [['interested', 'Interested', 'primary'], ['applied', 'Applied', ''], ['dismiss', 'Dismiss', 'danger']],
  };
  /** The status a Scout decision gives: that button is off when it already has it. */
  const SCOUT_GIVES = { interested: 'interested', applied: 'applied', dismiss: 'dismissed' };
  /** Notes typed under a request, kept across redraws (not across a reload of the page). */
  const decideNotes = new Map();
  /** One request id per (item, decision, note) until a sure answer: a retry after no answer is a repeat, not a second decision. */
  const decideIds = new Map();
  /** Notes sent with a 202, by key: the status the item had. Kept until the row shows the decision took (or failed). */
  const decideSent = new Map();

  /** Past its deadline: Interested would be marked expired again by the next scan (as on the desktop). */
  const scoutClosed = (o) => o.status === 'expired' || (!!o.deadline && typeof o.daysLeft === 'number' && o.daysLeft < 0);

  /** A note, then one button per decision; each opens the confirm sheet. */
  function decideBox(kind, item) {
    const key = `decide/${kind}/${item.id}`;
    // A sent note goes once the row shows the new status; a failure keeps it to try again.
    if (decideSent.has(key) && !item.phase && (item.error || item.status !== decideSent.get(key))) {
      if (!item.error) decideNotes.delete(key);
      decideSent.delete(key);
    }
    const cant = kind === 'tech' ? state.techCantDecide : state.scoutCantDecide;
    if (cant) return el('p', { class: 'muted small', text: `Can't be decided from here: ${plain(cant)}` });
    const box = el('div', { class: 'decide' });
    const area = el('textarea', { rows: '2', maxlength: '4000', placeholder: 'A note (optional), sent to master with it', 'aria-label': `Note on ${plain(item.id)}` });
    area.value = decideNotes.get(key) || '';
    area.addEventListener('input', () => { if (area.value) decideNotes.set(key, area.value); else decideNotes.delete(key); });
    const pending = item.phase === 'deciding' || item.phase === 'sent';
    const closed = kind === 'scout' && scoutClosed(item);
    area.disabled = pending;
    const buttons = DECIDE[kind].map(([decision, label, cls]) => {
      const b = el('button', { type: 'button', class: cls, text: `${label}…` });
      b.disabled = pending || (kind === 'scout' && (item.status === SCOUT_GIVES[decision] || (decision === 'interested' && closed)));
      b.addEventListener('click', () => askDecide(kind, item, decision));
      return b;
    });
    box.append(el('h4', { text: kind === 'tech' ? 'Decide' : 'Triage' }), area, el('div', { class: 'row' }, ...buttons));
    if (closed) box.append(el('p', { class: 'muted small', text: 'Its deadline has passed: Interested would be marked expired again by the next scan.' }));
    if (pending) box.append(el('p', { class: 'muted small', text: 'Being recorded on the desktop…' }));
    const note = notes.get(key);
    if (note) box.append(el('div', { class: 'error', role: 'alert', text: note }));
    return box;
  }

  /** Decided and recorded, but master couldn't be told: said, as on the desktop. */
  function unsentView(list, where) {
    const rows = (Array.isArray(list) ? list : []).filter((u) => u && typeof u === 'object');
    return rows.length ? el('div', { class: 'banner', role: 'alert' },
      el('div', { text: `Recorded, but master wasn't told; send it again from the desktop (${where}):` }),
      ...rows.map((u) => el('div', { class: 'small', text: `${plain(u.id)}: ${plain(u.error)}` }))) : null;
  }

  function askDecide(kind, item, decision) {
    const key = `decide/${kind}/${item.id}`;
    const [, label] = DECIDE[kind].find(([d]) => d === decision);
    const note = (decideNotes.get(key) || '').trim();
    const what = kind === 'tech'
      ? (decision === 'approve'
        ? 'Records it as approved in the tech watch and tells master, as Approve on the desktop does. Nothing is installed: adopting it is its own story later.'
        : 'Records it as declined in the tech watch and tells master, as Decline on the desktop does.')
      : `Marks it ${SCOUT_GIVES[decision]} in Scout and tells master, as ${label} on the desktop does.`;
    openConfirm({
      title: `${label}: ${plain(item.id)}?`,
      what,
      body: [plain(item.title), note ? `Your note: ${note}` : 'No note.'].join('\n\n'),
      ok: label,
      danger: decision === 'decline' || decision === 'dismiss',
      onOk: async () => {
        notes.delete(key);
        const rid = `${key}/${decision}/${note}`;
        if (!decideIds.get(rid)) decideIds.set(rid, requestId());
        const { status, data, sure } = await post('/api/decide', {
          kind, id: item.id, decision, note, version: item.version || '', requestId: decideIds.get(rid),
        });
        if (sure) decideIds.delete(rid);
        const sent = status === 202;
        const message = sent ? 'Sent to the desktop: it records the decision, then tells master.'
          : (data.error || `Not sent (HTTP ${status}).`);
        // Success is said in the flash and then by the row itself (its
        // phase, then its new status); only a refusal stays under it.
        if (!sent) notes.set(key, message);
        if (sent) decideSent.set(key, item.status);
        flash(`${plain(item.id)}: ${message}`);
        focusAfter = `[data-key="${CSS.escape(`${kind}/${item.id}`)}"] > summary`;
        await reload();
      },
    });
  }

  /** Files the desktop couldn't read: so a broken store isn't taken for an empty one. */
  function problemsView(list) {
    return list && list.length ? el('div', { class: 'banner', role: 'alert' },
      el('div', { text: 'Some files couldn\'t be read on the desktop, so this list may be incomplete:' }),
      ...list.map((p) => el('div', { class: 'small', text: plain(p) }))) : null;
  }

  /** "being decided on the desktop" or why the decision failed. */
  function phaseTag(item) {
    if (item.phase === 'deciding' || item.phase === 'sent') return el('span', { class: 'tag warn', text: 'being decided on the desktop' });
    if (item.error) return el('span', { class: 'tag warn', text: 'decision failed on the desktop' });
    return null;
  }

  /** Tech (v0.16): the requests waiting for a decision; decided at the desk. */
  function techView(list, problems) {
    const head = [problemsView(problems), unsentView(state.techUnsent, 'Tech, Ctrl+E')];
    if (!list.length) return [...head, el('p', { class: 'muted', text: problems && problems.length ? 'No readable requests waiting.' : 'No technology requests waiting.' })];
    return [...head, el('p', { class: 'muted small readonly', text: canDecide()
      ? 'Open a request to read it; Approve or Decline is at its end, after a confirm screen.'
      : 'Read-only here: approve or decline in the desktop app (Tech, Ctrl+E), or turn on deciding from the phone there (📱).' }),
      ...list.map((r) => rowItem(`tech/${r.id}`, [
        el('div', { class: 'row-title', text: plain(r.title) }),
        el('div', { class: 'meta' }, el('span', { text: [r.emoji, plain(r.agent)].filter(Boolean).join(' ') }),
          el('span', { text: (r.current ? `${plain(r.current)} → ` : '') + plain(r.technology) }),
          r.effort ? el('span', { class: 'tag', text: `effort ${plain(r.effort)}` }) : null,
          el('span', { class: r.status === 'needs-info' ? 'tag warn' : 'tag', text: TECH_STATUS[r.status] || plain(r.status) }),
          phaseTag(r),
          ...supporterList(r).map((s) => el('span', { class: 'tag', text: `+ ${[plain(s.emoji), plain(s.agent) || 'agent'].filter(Boolean).join(' ')}` })))],
      [r.error ? el('div', { class: 'error', text: plain(r.error) }) : null,
        r.distinctNote ? field('Not a duplicate', r.distinctNote) : null, field('Why', r.why), field('Benefit', r.benefit), field('Maturity', r.maturity), field('Risk', r.risk),
        r.status === 'needs-info' && r.userNote ? field('You asked', r.userNote) : null, ...links(r.links, '', r.moreEvidence),
        ...supportersView(supporterList(r)), canDecide() ? decideBox('tech', r) : null]))];
  }

  const supporterList = (r) => (Array.isArray(r.supporters) ? r.supporters : []).filter((s) => s && typeof s === 'object');

  /** Other agents backing a request: who, when, their note and links. */
  function supportersView(list) {
    if (!list || !list.length) return [];
    return [el('div', { class: 'field' }, el('h4', { text: `Backed by ${list.length} ${list.length === 1 ? 'agent' : 'agents'}` })),
      ...list.map((s) => el('div', { class: 'field supporter' },
        el('p', { class: 'who', text: [plain(s.emoji), plain(s.agent) || 'agent', s.at ? `· ${plain(s.at).slice(0, 10)}` : ''].filter(Boolean).join(' ') }),
        s.note ? el('p', { text: plain(s.note) }) : null,
        ...links(s.links, '', s.moreEvidence)))];
  }

  const KIND = { call: 'call for startups' };
  const dayText = (d) => new Date(`${d}T12:00:00`).toLocaleDateString(undefined, { day: 'numeric', month: 'short', year: 'numeric' });

  function deadlineText(o) {
    if (!o.deadline) return o.badDates ? `dates unreadable: ${plain(o.badDates)}` : 'no deadline';
    const d = o.daysLeft;
    if (typeof d !== 'number') return dayText(o.deadline);
    if (d < 0) return `${dayText(o.deadline)} · closed ${-d} ${-d === 1 ? 'day' : 'days'} ago`;
    if (d === 0) return `${dayText(o.deadline)} · due today`;
    return `${dayText(o.deadline)} · ${d} ${d === 1 ? 'day' : 'days'} left`;
  }

  /** Countries picked in the Scout tab (v0.17); none: every country. */
  let scoutCountries = [];
  try { scoutCountries = JSON.parse(sessionStorage.getItem('herdr-master-countries') || '[]'); } catch { scoutCountries = []; }
  if (!Array.isArray(scoutCountries)) scoutCountries = [];
  const inCountries = (o) => !scoutCountries.length
    || (o.countries && o.countries.length ? o.countries.some((c) => scoutCountries.includes(c)) : scoutCountries.includes('Unknown'));

  let countryFilterOpen = false;
  /** Chips that wrap: all countries, or several picked. */
  function countryFilter(countries) {
    const names = countries.map((c) => c.name);
    const keep = () => { try { sessionStorage.setItem('herdr-master-countries', JSON.stringify(scoutCountries)); } catch { /* not kept */ } };
    const before = scoutCountries.length;
    scoutCountries = scoutCountries.filter((c) => names.includes(c));  // gone from the findings: dropped
    if (scoutCountries.length !== before) keep();
    const chip = (label, pressed, name, onClick) => {
      const b = el('button', { type: 'button', class: 'chip', 'data-name': name, 'aria-pressed': pressed ? 'true' : 'false', text: label });
      b.addEventListener('click', () => {
        onClick(); keep(); render(true);
        // The redraw replaced the chip: the focus goes back to its new one.
        const again = [...document.querySelectorAll('.chips .chip')].find((c) => c.dataset.name === name);
        if (again) again.focus();
      });
      return b;
    };
    const chips = el('div', { class: 'chips', role: 'group', 'aria-label': 'Country' },
      chip('All countries', !scoutCountries.length, '', () => { scoutCountries = []; }),
      ...countries.map((c) => chip(`${c.flag ? c.flag + ' ' : ''}${plain(c.name)} (${c.count})`, scoutCountries.includes(c.name), c.name, () => {
        scoutCountries = scoutCountries.includes(c.name) ? scoutCountries.filter((x) => x !== c.name) : [...scoutCountries, c.name];
      })));
    // Folded to one line until tapped, so a long list of countries doesn't
    // push the opportunities off the screen; it stays as the user left it.
    const picked = scoutCountries.length ? scoutCountries.map(plain).join(', ') : 'All countries';
    const box = el('details', { class: 'filter' }, el('summary', { text: `Country: ${picked}` }), chips);
    box.open = countryFilterOpen;
    box.addEventListener('toggle', () => { countryFilterOpen = box.open; });
    return box;
  }

  function countryTags(o) {
    if (!o.countries || !o.countries.length) return [el('span', { class: 'tag muted', text: 'country unknown' })];
    return o.countries.map((c, i) => el('span', { class: 'tag', text: `${(o.flags && o.flags[i]) ? o.flags[i] + ' ' : ''}${plain(c)}` }));
  }

  /** Scout (v0.16): opportunities, soonest deadline first; triaged at the desk. */
  function scoutView(all, problems, total, countries) {
    const head = [problemsView(problems), unsentView(state.scoutUnsent, 'Scout, Ctrl+O')];
    if (total > all.length) head.push(el('p', { class: 'muted small', text: `Showing ${all.length} of ${total}; the rest are on the desktop.` }));
    if (countries && countries.length) {
      // Counted in what the phone has (the desktop's order and flags), so a
      // chip's number is the rows it shows.
      const counted = countries.map((c) => ({ ...c,
        count: all.filter((o) => (o.countries && o.countries.length ? o.countries.includes(c.name) : c.name === 'Unknown')).length }));
      head.push(countryFilter(counted));
    } else {
      scoutCountries = [];  // nothing to pick from: a kept pick mustn't hide everything
    }
    const list = all.filter(inCountries);
    if (all.length && !list.length) return [...head, el('p', { class: 'muted', text: total > all.length
      ? `None of the ${all.length} shown here are in the countries picked; more are on the desktop.` : 'None in the countries picked.' })];
    if (!list.length) return [...head, el('p', { class: 'muted', text: problems && problems.length ? 'No readable opportunities to triage.' : 'No opportunities to triage.' })];
    return [...head, el('p', { class: 'muted small readonly', text: canDecide()
      ? 'Open one to read it; Interested, Applied or Dismiss is at its end, after a confirm screen.'
      : 'Read-only here: mark them interested, applied or dismissed in the desktop app (Scout, Ctrl+O), or turn on deciding from the phone there (📱).' }),
      ...list.map((o) => {
        const urgent = o.deadline && o.daysLeft >= 0 && o.daysLeft < 7 && o.status !== 'applied';
        const dates = [o.start, o.end].filter(Boolean).map(dayText).join(' – ');
        return rowItem(`scout/${o.id}`, [
          el('div', { class: 'row-title', text: plain(o.title) }),
          el('div', { class: 'meta' },
            el('span', { class: urgent ? 'urgent' : '', text: `⏳ ${deadlineText(o)}` }),
            el('span', { class: 'fit', 'aria-label': `fit ${o.fit} of 5`, text: '●'.repeat(o.fit) + '○'.repeat(5 - o.fit) }),
            el('span', { class: 'tag', text: KIND[o.kind] || plain(o.kind) }),
            o.verified === false ? el('span', { class: 'tag warn', text: 'unverified' }) : null,
            ...countryTags(o),
            o.status !== 'new' ? el('span', { class: 'tag', text: plain(o.status) }) : null,
            phaseTag(o),
            o.org ? el('span', { text: plain(o.org) }) : null,
            o.location ? el('span', { text: `📍 ${plain(o.location)}` }) : null,
            o.cost ? el('span', { text: `💳 ${plain(o.cost)}` }) : null)],
        [o.error ? el('div', { class: 'error', text: plain(o.error) }) : null, field('Summary', o.summary), field('Why it fits', o.why), field('Eligibility', o.eligibility),
          field("What we'd get", o.offer), field('What it takes', o.ask), field('Dates', dates),
          o.source ? field('Found via', o.source) : null, o.userNote ? field('Your note', o.userNote) : null,
          ...links(o.links, /^https?:\/\//i.test(o.url || '') ? o.url : '', o.moreEvidence), canDecide() ? decideBox('scout', o) : null]);
      })];
  }

  /** The bottom tab bar: a count on Cards (need you), Tech (waiting), Scout (new). */
  function drawTabs(tabs) {
    const bar = $('tabbar');
    bar.hidden = tabs.length < 2;
    document.body.classList.toggle('tabs', !bar.hidden);
    // The buttons are kept and updated in place, so a tap that lands
    // during a refresh isn't lost.
    const ids = tabs.map((t) => t[0]).join();
    if (bar.dataset.ids !== ids) {
      bar.dataset.ids = ids;
      bar.replaceChildren(...tabs.map(([id, label]) => {
        const button = el('button', { type: 'button', role: 'tab', 'data-tab': id },
          el('span', { text: label }), el('span', { class: 'count' }));
        button.addEventListener('click', () => {
          if (tab === id) { scrollTo({ top: 0, behavior: 'smooth' }); return; }
          tab = id;
          try { sessionStorage.setItem('herdr-master-tab', id); } catch { /* not kept */ }
          render(true);
          scrollTo(0, 0);
        });
        return button;
      }));
    }
    tabs.forEach(([id, , count], i) => {
      const button = bar.children[i];
      button.setAttribute('aria-selected', tab === id ? 'true' : 'false');
      const badge = button.querySelector('.count');
      badge.textContent = count ? String(count) : '';
      badge.hidden = !count;
    });
  }

  function cardView(card, full) {
    const blocked = card.status === 'blocked';
    const node = el('article', { 'data-agent': card.agent, class: `card${needsYou(card) ? ' needs' : ''}${blocked ? ' blocked' : ''}` },
      el('h3', {}, el('span', { class: `dot ${String(card.status).replace(/[^a-z]/g, '')}`, 'aria-hidden': 'true' }), plain(card.title),
        el('span', { class: 'muted small', text: card.gone ? 'gone' : card.status })),
      card.role && card.role.title ? el('div', { class: 'role muted small', text: roleLine(card.role) }) : null,
      card.headline ? el('div', { class: 'headline', text: card.headline }) : null);
    if (!full) return node;
    if (card.briefing) {
      const details = el('details', {}, el('summary', { text: 'Briefing' }), el('div', { class: 'briefing', text: card.briefing }));
      details.open = openBriefings.has(card.agent);
      details.addEventListener('toggle', () => {
        if (details.open) openBriefings.add(card.agent); else openBriefings.delete(card.agent);
      });
      node.append(details);
    }
    if (blocked && card.prompt) node.append(promptView(card));
    // Picks are a draft until Submit sends the card's answers together.
    const key = `card/${card.agent}`;
    const submit = el('button', { type: 'button', class: 'primary' });
    const hint = el('div', { class: 'muted small' });
    const update = () => {
      const n = drafted(card).length;
      const sending = busy.has(key);
      submit.textContent = sending ? 'Submitting…' : n > 1 ? `Submit ${n} answers` : 'Submit';
      submit.disabled = sending || n === 0;
      hint.textContent = sending ? 'Sending to master…'
        : n ? 'Not sent yet: you can still change your picks. Submit sends them together.'
          : 'Pick or write answers, then Submit.';
    };
    for (const q of card.questions) node.append(questionView(card, q, update));
    if (card.questions.some((q) => !q.state)) {
      update();
      submit.addEventListener('click', () => submitCard(card.agent));
      node.append(el('div', { class: 'submit' }, el('div', { class: 'row' }, submit), hint,
        notes.has(key) ? el('div', { class: 'error', role: 'alert', text: notes.get(key) }) : null));
    }
    return node;
  }

  /**
   * Keeps the drafts in line with the cards: a draft goes only when its
   * question was answered, removed or reworded (the user is told if a note
   * is lost), or its card has been gone a day. Picks the question no longer
   * offers are dropped. A card whose drafts change gets a new request id.
   */
  function tidyDrafts(cards) {
    const DAY = 24 * 3600 * 1000;
    const lost = [];
    const touched = new Set();
    for (const [key, d] of [...drafts]) {
      if (busy.has(`card/${d.card}`)) continue;
      const card = cards.find((c) => c.agent === d.card);
      if (!card) {
        // Maybe only for a moment (a restart): kept, unless it's old.
        if (Date.now() - d.at > DAY) { drafts.delete(key); touched.add(d.card); }
        continue;
      }
      const q = card.questions.find((x) => x.id === d.question);
      const reason = !q ? 'is no longer asked' : q.state ? 'was answered' : (d.qtext && q.text !== d.qtext) ? 'changed' : '';
      if (reason) {
        drafts.delete(key);
        touched.add(d.card);
        if (d.text.trim() || d.options.length) lost.push(`“${plain(d.qtext || d.question).slice(0, 60)}” ${reason}`);
        continue;
      }
      // Only picks the question still offers (master may have rewritten it).
      const offered = q.kind === 'text' ? [] : q.options.map((o) => o.id);
      let options = d.options.filter((id) => offered.includes(id));
      if (q.kind !== 'multi') options = options.slice(0, 1);
      const text = q.kind === 'text' || q.allowText ? d.text : '';
      if (options.length !== d.options.length || text !== d.text) {
        if (text !== d.text && d.text.trim()) lost.push(`your note on “${plain(q.text).slice(0, 60)}” (it takes none now)`);
        d.options = options;
        d.text = text;
        if (!d.qtext) d.qtext = q.text;
        touched.add(d.card);
        if (!options.length && !text.trim()) drafts.delete(key);
      }
    }
    for (const agent of touched) forgetRequestIds(agent);
    // An old error under Submit is dropped once the card has nothing open.
    for (const c of cards) if (!c.questions.some((q) => !q.state)) notes.delete(`card/${c.agent}`);
    if (touched.size) saveDrafts();
    if (lost.length) flash(`Draft dropped: ${lost.join('; ')}.`);
  }

  /**
   * Draws the state. A poll (force false) waits while the user types or the
   * confirm sheet is open; the user's own actions always draw.
   */
  function render(force) {
    if (!state || view !== 'state') return;
    if (!force && (typing() || !$('confirm').hidden)) { deferred = true; return; }
    deferred = false;
    // A box removed by the redraw sends no focusout everywhere: the
    // keyboard state is read again once the page is drawn.
    queueMicrotask(syncTyping);
    if (firstRender) {
      firstRender = false;
      // Back on the page with decisions waiting: the inbox first (v0.18).
      const awake = state.decisionsTop || 0;
      if (!savedTab && awake > 0) tab = 'decisions';
      else if (!savedTab && state.needsYou > 0) tab = 'cards';
    }
    const cards = state.cards || [];
    tidyDrafts(cards);

    const needs = cards.filter((c) => !c.gone && needsYou(c));
    const blocked = cards.filter((c) => !c.gone && !needsYou(c) && c.status === 'blocked');
    const rest = cards.filter((c) => !needs.includes(c) && !blocked.includes(c));
    const parts = [];
    $('summary').textContent = [
      `${state.needsYou || 0} need you`,
      `master ${state.master}`,
      state.pending ? `${state.pending} undelivered` : '',
      state.herdr ? '' : 'herdr offline',
    ].filter(Boolean).join(' · ');

    const tabs = [];
    if (Array.isArray(state.decisions)) tabs.push(['decisions', 'Decide', state.decisionsTop || 0]);  // the top 5 only, as on the desktop
    tabs.push(['cards', 'Cards', state.needsYou || 0]);
    if (Array.isArray(state.team) && state.team.length) tabs.push(['team', 'Team', 0]);
    // A count, or "!" when the desktop couldn't read some of its files.
    const mark = (n, problems) => n || (problems && problems.length ? '!' : 0);
    if (Array.isArray(state.tech)) tabs.push(['tech', 'Tech', mark(state.tech.filter((r) => r.status === 'proposed' && !r.phase).length, state.techProblems)]);
    if (Array.isArray(state.scout)) tabs.push(['scout', 'Scout', mark(state.scoutNew || 0, state.scoutProblems)]);
    if (state.links && typeof state.links === 'object') tabs.push(['links', 'Links', 0]);
    if (!tabs.some((t) => t[0] === tab)) {
      const names = { team: 'Team', tech: 'Tech', scout: 'Scout', decisions: 'Decisions', links: 'Links' };
      if (names[tab]) flash(`${names[tab]} isn't available from the desktop right now; showing the cards.`);
      tab = 'cards';
      try { sessionStorage.setItem('herdr-master-tab', tab); } catch { /* not kept */ }
    }
    drawTabs(tabs);
    const forget = el('button', { type: 'button', class: 'danger', text: 'Forget this phone' });
    forget.addEventListener('click', forgetPhone);
    const footer = el('section', {}, el('p', { class: 'muted small', text: `Paired as ${state.device}.` }), el('div', { class: 'row' }, forget));
    if (tab === 'decisions') {
      const n = state.decisionsTop || 0, b = state.decisionBlockers || 0, later = state.decisionsLater || 0;
      $('main').replaceChildren(el('section', {},
        el('h2', { text: `Top decisions · ${n} waiting${b ? ` · ${b} ${b === 1 ? 'blocker' : 'blockers'}` : ''}` }),
        // Everything not in the top: under "+N more from …" or in Later below.
        later ? el('p', { class: 'muted small', text: `and ${later} more below` }) : null,
        ...decisionsView(state.decisions)), footer);
      return;
    }
    if (tab === 'links') { $('main').replaceChildren(el('section', { class: 'links' }, el('h2', { text: 'Links' }), ...linksView(state.links)), footer); return; }
    if (tab === 'team') { $('main').replaceChildren(el('section', {}, el('h2', { text: 'Team' }), teamView(state.team)), footer); return; }
    if (tab === 'tech') { $('main').replaceChildren(el('section', {}, el('h2', { text: 'Tech' }), ...techView(state.tech, state.techProblems)), footer); return; }
    if (tab === 'scout') { $('main').replaceChildren(el('section', {}, el('h2', { text: 'Scout' }), ...scoutView(state.scout, state.scoutProblems, state.scoutTotal || 0, state.scoutCountries || [])), footer); return; }

    if (needs.length) parts.push(el('section', {}, el('h2', { text: 'Needs you' }), ...needs.map((c) => cardView(c, true))));
    if (blocked.length) parts.push(el('section', {}, el('h2', { text: 'Blocked' }), ...blocked.map((c) => cardView(c, true))));
    if (!needs.length && !blocked.length) parts.push(el('p', { class: 'muted', text: 'Nothing needs you right now.' }));

    if (state.reply && (state.reply.text || state.reply.problem)) {
      parts.push(el('section', {}, el('h2', { text: `Master's last reply ${state.reply.time || ''}` }),
        el('div', { class: 'card' }, el('div', { class: state.reply.text ? 'briefing' : 'muted', text: state.reply.text || state.reply.problem }))));
    }

    if (state.scope && state.scope.freeText) {
      const area = el('textarea', { 'aria-label': 'Message to master', placeholder: `Message to ${state.target || 'master'}`, maxlength: '4000' });
      area.value = messageDraft;
      const send = el('button', { type: 'button', class: 'primary', text: busy.has('message') ? 'Sending…' : 'Send to master' });
      send.disabled = busy.has('message') || !messageDraft.trim();
      area.addEventListener('input', () => {
        messageDraft = area.value;
        messageRid = '';
        send.disabled = busy.has('message') || !messageDraft.trim();
      });
      send.addEventListener('click', sendMessage);
      parts.push(el('section', {}, el('h2', { text: 'Message' }),
        el('div', { class: 'card' }, area, el('div', { class: 'row' }, send),
          notes.has('message') ? el('div', { class: 'muted small', role: 'status', text: notes.get('message') }) : null)));
    }

    if (rest.length) parts.push(el('section', {}, el('h2', { text: 'Others' }), ...rest.map((c) => cardView(c, false))));


    parts.push(footer);
    $('main').replaceChildren(...parts);
  }

  // The keyboard (v0.16): while a box in the page has the focus the tab bar
  // steps aside, and the box is brought into view above the keyboard once
  // the viewport has shrunk for it.
  const boxFocused = () => {
    const a = document.activeElement;
    return !!a && /^(TEXTAREA|INPUT)$/.test(a.tagName) && $('main').contains(a);
  };
  function syncTyping() {
    document.body.classList.toggle('typing', boxFocused() && keyboardOpen());
  }
  // The keyboard is taken as open while the visible height is well under
  // the layout's (or when there's no visualViewport to tell).
  const keyboardOpen = () => !window.visualViewport || window.visualViewport.height < innerHeight * 0.85
    || document.activeElement === lastFocusedBox;
  let lastFocusedBox = null;
  function keepInView() {
    const a = document.activeElement;
    if (!a || !(a.tagName === 'TEXTAREA' || a.tagName === 'INPUT') || !$('main').contains(a)) return;
    // The card's Submit too, when both fit; the box wins when they don't.
    const submit = a.closest('article') && a.closest('article').querySelector('.submit');
    if (submit) submit.scrollIntoView({ block: 'nearest' });
    a.scrollIntoView({ block: 'nearest' });
  }
  document.addEventListener('focusin', (e) => {
    if (!(e.target instanceof HTMLElement) || !$('main').contains(e.target) || !/^(TEXTAREA|INPUT)$/.test(e.target.tagName)) return;
    lastFocusedBox = e.target;
    document.body.classList.add('typing');
    setTimeout(keepInView, 350);
  });
  document.addEventListener('focusout', () => {
    setTimeout(() => { if (!boxFocused()) { lastFocusedBox = null; document.body.classList.remove('typing'); } }, 0);
  });
  if (window.visualViewport) {
    let lastHeight = window.visualViewport.height;
    window.visualViewport.addEventListener('resize', () => {
      const vv = window.visualViewport;
      const shrank = vv.height < lastHeight - 1;
      const grewBack = vv.height >= innerHeight * 0.85 && vv.height > lastHeight + 1;
      lastHeight = vv.height;
      if (vv.scale > 1.01) return;  // pinch-zoom: leave the page where the user put it
      if (grewBack) {
        // The keyboard closed (Android's Back keeps the focus): the tab bar returns.
        lastFocusedBox = null;
        document.body.classList.remove('typing');
      } else if (shrank && boxFocused()) {
        lastFocusedBox = document.activeElement;
        document.body.classList.add('typing');
        keepInView();
      }
    });
  }

  loadDrafts();
  if (notificationsOn()) registerWorker();  // so a click on an earlier notification finds it
  load();
})();
