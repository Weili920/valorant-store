// Checks the pure functions of src/ui.html: the code between its "core" and "page" marker lines.
// Run: node tests/ui.test.js
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('assert/strict');

const html = fs.readFileSync(path.join(__dirname, '..', 'src', 'ui.html'), 'utf8');
const from = html.indexOf('// ---------- core (pure: no DOM) ----------');
const to = html.indexOf('// ---------- page ----------');
assert.ok(from > 0 && to > from, 'marker lines not found in src/ui.html');
const ctx = vm.createContext({});
vm.runInContext(html.slice(from, to), ctx);
const get = name => vm.runInContext(name, ctx);

let failed = 0, passed = 0;
function test(name, fn) {
  try {
    fn();
    passed++;
  } catch (e) {
    failed++;
    console.log(`FAIL ${name}\n  ${e.message.split('\n').join('\n  ')}`);
  }
}
const has = (s, part) => assert.ok(s.includes(part), `expected ${JSON.stringify(part)} in\n${s}`);
const hasNot = (s, part) => assert.ok(!s.includes(part), `didn't expect ${JSON.stringify(part)} in\n${s}`);

const esc = get('esc'), commas = get('commas'), color = get('color'), endsIn = get('endsIn');
test('escaping', () => {
  assert.equal(esc(`<a href="x">Tom & 'Jerry'</a>`), '&lt;a href=&quot;x&quot;&gt;Tom &amp; &#39;Jerry&#39;&lt;/a&gt;');
  assert.equal(esc(''), '');
});
test('thousands', () => {
  assert.equal(commas(0), '0');
  assert.equal(commas(875), '875');
  assert.equal(commas(1775), '1,775');
  assert.equal(commas(1234567), '1,234,567');
});
test('only #rrggbb is a color', () => {
  assert.equal(color('#5a9fe2'), '#5a9fe2');
  assert.equal(color('#5A9FE2'), '#5A9FE2');
  assert.equal(color('red'), '');
  assert.equal(color('#fff;background:url(x)'), '');
  assert.equal(color(''), '');
  assert.equal(color(undefined), '');
});
test('time left in the night market', () => {
  assert.equal(endsIn(4 * 86400 + 12 * 3600 + 59), 'Ends in 4d 12h');
  assert.equal(endsIn(86400), 'Ends in 1d 0h');
  assert.equal(endsIn(5 * 3600 + 20 * 60), 'Ends in 5h 20m');
  assert.equal(endsIn(20 * 60 + 30), 'Ends in 20m');
  assert.equal(endsIn(10), 'Ends in 1m');
  assert.equal(endsIn(-5), 'Ends in 1m');
});

const cardInside = get('cardInside'), cardsHtml = get('cardsHtml');
test('a card', () => {
  const c = cardInside({ name: 'Prime <Vandal>', icon: 'https://x/y.png?a=1&b=2', tier: '#5a9fe2', vp: 1775 });
  has(c, '<img src="https://x/y.png?a=1&amp;b=2" alt="">');
  has(c, '<div class="name">Prime &lt;Vandal&gt;</div>');
  has(c, '<span class="vp">1,775 VP</span>');
  has(c, '<span class="dot" style="background:#5a9fe2"></span>');
});
test('a card without picture, price or rarity', () => {
  const c = cardInside({ name: 'Unknown skin', icon: '', tier: 'oops', vp: -1 });
  has(c, '<div class="noimg"></div>');
  has(c, '<span class="vp"></span>');
  hasNot(c, 'class="dot"');
});
test('four cards in a grid', () => {
  const g = cardsHtml([1, 2, 3, 4].map(i => ({ name: 'S' + i, icon: '', tier: '', vp: 875 })));
  assert.equal(g.match(/class="card"/g).length, 4);
  assert.ok(g.startsWith('<div class="grid">'));
});

const nightHtml = get('nightHtml');
const deal = (id, over = {}) => ({ id, name: 'Skin ' + id, icon: '', tier: '#d1548d', vp: 1189, base: 1775, off: 33, open: false, ...over });
test('night market: face down unless turned', () => {
  const n = nightHtml({ left: 3600 * 5, cards: [deal('b1', { open: true }), deal('b2'), deal('b3')] }, new Set(['b3']));
  has(n, '<div class="flip open" data-id="b1"');
  has(n, '<div class="flip" data-id="b2"');
  has(n, '<div class="flip open" data-id="b3"');
  has(n, 'style="--tier:#d1548d"');
  has(n, '<span class="nm-ends">Ends in 5h 0m</span>');
});
test('night market: the price before the discount', () => {
  const n = nightHtml({ left: 600, cards: [deal('b1')] }, new Set());
  has(n, '<div class="was"><s>1,775</s><span class="off">-33%</span></div>');
  has(n, '<span class="vp">1,189 VP</span>');
  const none = nightHtml({ left: 600, cards: [deal('b1', { off: 0 })] }, new Set());
  has(none, '<div class="was"><s>1,775</s></div>');
  const unknown = nightHtml({ left: 600, cards: [deal('b1', { vp: -1, tier: '' })] }, new Set());
  hasNot(unknown, 'class="was"');
  hasNot(unknown, '--tier');
});

const storeHtml = get('storeHtml'), REMOVE_SURE = get('REMOVE_SURE');
const items = [{ name: 'A', icon: '', tier: '', vp: 875 }];
test('an account in each state', () => {
  const s = storeHtml([
    { profile: '', name: 'Player', tag: 'TW1', state: 'ready', items, night: null },
    { profile: 'acc-1', name: '', tag: '', state: 'loading', items: [] },
    { profile: 'acc-2', name: 'Two', tag: '', state: 'signedout', items: [] },
    { profile: 'acc-3', name: 'Three', tag: '1', state: 'failed', error: 'Riot <down>', items: [] },
  ]);
  assert.equal(s.match(/<section>/g).length, 4);
  has(s, '<div class="who">Player<span class="tag">#TW1</span></div>');
  has(s, '<div class="who">Riot account</div>');
  has(s, '<div class="who">Two</div>');
  has(s, '<p>Loading...</p>');
  has(s, '<button data-verb="signin" data-profile="acc-2">Sign in</button>');
  has(s, '<p>Riot &lt;down&gt;<button data-verb="retry" data-profile="acc-3">Retry</button></p>');
  has(s, 'data-verb="remove" data-profile="">Remove</button>');
  hasNot(s, 'class="nm"');
  assert.ok(s.endsWith('<button class="add" data-verb="add">+ Add account</button>'));
});
test('the night market under its account', () => {
  const s = storeHtml([{ profile: '', name: 'P', tag: '', state: 'ready', items, night: { left: 60, cards: [deal('b1')] } }]);
  assert.ok(s.indexOf('class="grid"') < s.indexOf('class="nm"'));
});
test('a Remove waiting for the second click stays so', () => {
  const list = [{ profile: '', name: 'A', tag: '', state: 'loading', items: [] },
                { profile: 'acc-1', name: 'B', tag: '', state: 'loading', items: [] }];
  const s = storeHtml(list, { armed: 'acc-1' });
  has(s, `<button class="link armed" data-verb="remove" data-profile="acc-1">${REMOVE_SURE}</button>`);
  has(s, '<button class="link" data-verb="remove" data-profile="">Remove</button>');
  has(storeHtml(list, { armed: '' }), `<button class="link armed" data-verb="remove" data-profile="">${REMOVE_SURE}</button>`);
  assert.equal(storeHtml(list).match(/armed/g), null);
});
test('names are escaped', () => {
  const s = storeHtml([{ profile: 'p"x', name: '<b>', tag: '&', state: 'signedout', items: [] }]);
  has(s, '&lt;b&gt;<span class="tag">#&amp;</span>');
  has(s, 'data-profile="p&quot;x"');
  hasNot(s, '<b>');
});
test('no accounts: only the add button', () => {
  assert.equal(storeHtml([]), '<button class="add" data-verb="add">+ Add account</button>');
});

console.log(`${passed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
