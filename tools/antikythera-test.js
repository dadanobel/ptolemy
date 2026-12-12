#!/usr/bin/env node
/* antikythera-test.js [--out DIR] - src/antikythera/mirror.js and client.js against a real engine, outside the Mac.
 *
 * For every tests/antikythera/fixtures/*.html (a page laid out with what today's sites use): the page is loaded in headless
 * Chrome, written again by mirror.js, and the old-browser page is checked three ways:
 *   1. rules  - only what a browser of 2005-2010 takes: no script but client.js (which must parse as ECMAScript 3), no
 *               style property outside the list, one form, no element outside the list;
 *   2. look   - the old-browser page, shown by the same engine, against the original, pixel by pixel;
 *   3. fit    - with another font in the old browser, client.js brings every line back to the Mac's width;
 *   4. use    - for app.html, the posts an old browser would send (as web.c decodes them) are replayed by act() and the
 *               next snapshot must show what the site's own script did.
 * Needs Node with playwright, sharp and acorn, and a Chrome (PT_CHROME, default /usr/bin/google-chrome). A developer's
 * check: the engine build does not run it. Exit 0: all passed. */
'use strict';
const fs = require('fs'), path = require('path');
const need = (n) => { try { return require(n); } catch (e) { return require(path.join('/opt/npm-tools/node_modules', n)); } };
const { chromium } = need('playwright'), sharp = need('sharp'), acorn = need('acorn');
const root = path.resolve(__dirname, '..'), outArg = process.argv.indexOf('--out');
const out = outArg > 0 ? process.argv[outArg + 1] : null;
const mirror = fs.readFileSync(path.join(root, 'src/antikythera/mirror.js'), 'utf8'), client = fs.readFileSync(path.join(root, 'src/antikythera/client.js'), 'utf8');
const GIF = Buffer.from('R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7', 'base64');
const PROPS = new Set(('left top bottom width height overflow opacity position z-index font color text-decoration letter-spacing font-variant text-shadow white-space text-align ' +
    'background-color background-image background-repeat background-position -webkit-background-size border-top border-right border-bottom border-left ' +
    '-webkit-border-top-left-radius -webkit-border-top-right-radius -webkit-border-bottom-right-radius -webkit-border-bottom-left-radius -webkit-box-shadow').split(' '));
const TAGS = new Set('html head meta title style body form input div span a img select option textarea video script'.split(' '));
/* what each fixture's old page must say, beyond looking alike */
const CONTENT = {
    article: [[/>WORLD</, 'text-transform is applied to the text'], [/<a href="http:\/\/example\.org\/epicycle"/, 'a link keeps its address, as http:// for the gateway']],
    layers: [[/z-index:3">[\s\S]*A is over B[\s\S]*z-index:2">[\s\S]*B is under A/, 'boxes painted out of the document\'s order keep that order and get their layers'], [/overflow:auto/, 'a box that scrolls still scrolls'], [/>In the shadow:<[\s\S]*>the slotted name</, 'a web component shows its shadow tree and what is slotted into it'], [/position:fixed/, 'a fixed bar stays fixed'],
             [/<img src="\/_pt\/r\/t\/1\/\d+\.png"/, 'an inline SVG is an image of the gateway'], [/<img src="data:image\/png/, 'a canvas is an image']],
    modern: [[/>\u201c</, 'a ::before with text is written'], [/>\s?\u00b7\s+new</, 'a ::after with text is written'], [/<input type="text" name="n\d+"/, 'a search field is a text field']],
    app: [[/^(?![\s\S]*Details are shown)/, 'what is display:none is left out']],
};
let failed = 0;
const check = (ok, what) => { if (!ok) { failed++; console.log('  FAIL ' + what); } return ok; };

function rules(html, name) {
    const scripts = html.match(/<script[^>]*>[\s\S]*?<\/script>/g) || [];
    check(scripts.length === 2 && /src="\/_pt\/client\.js"/.test(scripts[0]) && /^<script type="text\/javascript">ptstart\(\d+,\d+,\d+\);<\/script>$/.test(scripts[1]), name + ': scripts are client.js and ptstart() only');
    for (const t of html.match(/<\/?([a-zA-Z0-9]+)/g) || [])
        if (!check(TAGS.has(t.replace(/[<\/]/g, '').toLowerCase()), name + ': element ' + t)) break;
    const decls = [];
    for (const m of html.matchAll(/style="([^"]*)"/g)) decls.push(m[1]);
    for (const m of (html.match(/<style[^>]*>([\s\S]*?)<\/style>/) || ['', ''])[1].matchAll(/\{([^}]*)\}/g)) decls.push(m[1]);
    const seen = new Set();
    for (const d of decls)
        for (const p of d.split(/;(?![^(]*\))/)) {
            const k = p.split(':')[0].trim();
            if (k) seen.add(k);
            if (/var\(|calc\(|flex|grid|linear-gradient\(|clamp\(/.test(p) && !/-webkit-gradient/.test(p)) check(false, name + ': modern value ' + p.slice(0, 60));
        }
    for (const k of seen) check(PROPS.has(k) || k === 'margin' || k === 'padding' || k === 'background' || k === 'border' || k === 'display', name + ': property ' + k);
    check((html.match(/<form/g) || []).length === 1, name + ': one form');
    check(!/\son(?!click="pt\(\d+\)"|change="pt\(\d+\)")[a-z]+="/.test(html.replace(/<title>[\s\S]*?<\/title>/, '')), name + ': no handlers but pt()');
}
async function shot(page) {
    const png = await page.screenshot({ fullPage: true });
    return sharp(png).removeAlpha().raw().toBuffer({ resolveWithObject: true });
}
async function look(a, b, name, floor) {
    const w = Math.min(a.info.width, b.info.width), h = Math.min(a.info.height, b.info.height);
    let off = 0;
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++) {
            const i = (y * a.info.width + x) * 3, j = (y * b.info.width + x) * 3;
            if (Math.abs(a.data[i] - b.data[j]) + Math.abs(a.data[i + 1] - b.data[j + 1]) + Math.abs(a.data[i + 2] - b.data[j + 2]) > 96) off++;
        }
    const same = 100 - 100 * off / (w * h);
    check(Math.abs(a.info.height - b.info.height) <= 2 && a.info.width === b.info.width, `${name}: page size ${b.info.width}x${b.info.height} against ${a.info.width}x${a.info.height}`);
    check(same >= floor, `${name}: ${same.toFixed(2)} % of pixels alike, ${floor} % wanted`);
    return same;
}
async function old(browser, html, rasters, js) { /* the old browser's side: its page, with the gateway's addresses answered */
    const page = await browser.newPage({ viewport: { width: 1000, height: 800 }, javaScriptEnabled: js !== false });
    await page.route(/^https?:/, (r) => r.abort());
    await page.route('**/_pt/**', (r) => {
        const u = new URL(r.request().url()), m = /\/_pt\/r\/[^/]+\/\d+\/(\d+)\.png$/.exec(u.pathname);
        if (m && rasters[m[1]]) return r.fulfill({ contentType: 'image/png', body: rasters[m[1]] });
        if (u.pathname === '/_pt/client.js') return r.fulfill({ contentType: 'text/javascript', body: client });
        return r.fulfill({ contentType: 'image/gif', body: GIF });
    });
    await page.route('http://fixture.test/', (r) => r.fulfill({ contentType: 'text/html; charset=utf-8', body: html }));
    await page.goto('http://fixture.test/');
    await page.waitForLoadState('networkidle');
    return page;
}
async function snap(page, profile, gen) {
    const s = await page.evaluate(([p, g]) => window.__antikythera.snapshot({ sid: 't', gen: g, profile: p }), [profile, gen]);
    const rs = {};
    for (const r of await page.evaluate((ids) => window.__antikythera.rasters(ids), s.svg)) rs[r.id] = Buffer.from(r.png.split(',')[1], 'base64');
    return { s, rs };
}
(async () => {
    try { acorn.parse(client, { ecmaVersion: 3 }); } catch (e) { check(false, 'client.js is not ECMAScript 3: ' + e.message); }
    const browser = await chromium.launch({ chromiumSandbox: true, args: ['--host-resolver-rules=MAP * ~NOTFOUND'], executablePath: process.env.PT_CHROME || '/usr/bin/google-chrome' });
    if (process.argv.includes('--corpus')) {
        if (!out) throw Error('--corpus requires --out DIR');
        const i = process.argv.indexOf('--compare');
        try { await require('./antikythera-corpus').run(browser, { mirror, client, GIF, sharp, shot, snap }, out, i < 0 ? null : process.argv[i + 1]); }
        finally { await browser.close(); }
        process.exitCode = failed ? 1 : 0;
        return;
    }
    if (process.argv.includes('--fonts')) {
        try { await require('./antikythera-font-test.js')(root, browser, mirror); }
        finally { await browser.close(); }
        return;
    }
    const dir = path.join(root, 'tests/antikythera/fixtures');
    for (const f of fs.readdirSync(dir).filter((f) => /\.html$/.test(f)).sort()) {
        const name = f.replace(/\.html$/, ''), page = await browser.newPage({ viewport: { width: 1000, height: 800 } });
        await page.route(/^https?:/, (r) => r.abort());
        await page.goto('file://' + path.join(dir, f));
        await page.addScriptTag({ content: mirror });
        const before = await shot(page);
        for (const profile of [2, 0]) {
            const t0 = Date.now(), { s, rs } = await snap(page, profile, 1), ms = Date.now() - t0, tag = `${name}/${profile ? 'safari' : 'legacy'}`;
            rules(s.html, tag);
            for (const [re, what] of CONTENT[name] || []) check(re.test(s.html), `${tag}: ${what}`);
            const o = await old(browser, s.html, rs), same = await look(before, await shot(o), tag, profile ? 97 : 90);
            console.log(`${tag}: ${s.nodes} elements -> ${(s.html.length / 1024).toFixed(1)} KiB in ${ms} ms, ${same.toFixed(2)} % alike`);
            if (name === 'article') { /* fit: the old browser has another font; every line must still take the Mac's width */
                const worst = await o.evaluate((mono) => {
                    const st = document.createElement('style');
                    st.textContent = '#pt span{font-family:' + (mono ? 'monospace' : 'serif') + ' !important}';
                    document.head.appendChild(st);
                    let before = 0, after = 0;
                    const spans = [...document.querySelectorAll('#pt span[w]')].filter((e) => e.textContent.length > 3);
                    for (const e of spans) before = Math.max(before, Math.abs(e.getBoundingClientRect().width - e.getAttribute('w')));
                    window.ptfit();
                    for (const e of spans) after = Math.max(after, Math.abs(e.getBoundingClientRect().width - e.getAttribute('w')));
                    return [before, after, spans.length];
                }, profile === 2);
                check(worst[0] > 20 && worst[1] <= (profile ? 2 : 40), `${tag}: fit, widest miss ${worst[0].toFixed(1)} px before and ${worst[1].toFixed(1)} px after over ${worst[2]} lines`);
            }
            if (out) { fs.mkdirSync(out, { recursive: true }); fs.writeFileSync(path.join(out, `${name}-${profile}.html`), s.html); await o.screenshot({ path: path.join(out, `${name}-${profile}.png`), fullPage: true }); }
            await o.close();
        }
        if (out) await page.screenshot({ path: path.join(out, `${name}-original.png`), fullPage: true });
        if (name === 'app') { /* use: what the old browser posts, replayed */
            let gen = 1;
            const text = async () => { const { s } = await snap(page, 2, ++gen); return s.html; };
            const post = async (p) => { await page.evaluate((q) => window.__antikythera.act(q), p); await page.evaluate(() => window.__antikythera.settled(150, 2000)); return text(); };
            let h = await text();
            const idOf = (re, what) => { const m = re.exec(h); check(!!m, 'app: ' + what + ' is in the old page'); return m ? +m[1] : 0; };
            const buttons = [...h.matchAll(/<input type="image" src="\/_pt\/t\.gif" name="c(\d+)"/g)].map((m) => +m[1]);
            check(buttons.length >= 4, 'app: the buttons are image inputs (' + buttons.length + ')');
            const inc = await page.evaluate(() => window.__antikythera.ids.get(document.getElementById('inc'))), reset = await page.evaluate(() => window.__antikythera.ids.get(document.getElementById('reset')));
            const submit = await page.evaluate(() => window.__antikythera.ids.get(document.querySelector('#f button'))), route = await page.evaluate(() => window.__antikythera.ids.get(document.getElementById('route')));
            const more = await page.evaluate(() => window.__antikythera.ids.get(document.getElementById('more')));
            check([inc, reset, submit, route, more].every((n) => n && buttons.includes(n)), 'app: Add one, Reset (a role), More (a pointer cursor), Add task and About can be clicked');
            const field = idOf(/<input type="text" name="n(\d+)"/, 'the text field'), box = idOf(/<input type="checkbox" name="k(\d+)"/, 'the check box'), menu = idOf(/<select name="n(\d+)"/, 'the menu');
            h = await post({ fields: {}, checks: [], click: { id: inc, x: 5, y: 5 } });
            h = await post({ fields: {}, checks: [], click: { id: inc, x: 5, y: 5 } });
            check(/>Count: 2</.test(h), 'app: two clicks on Add one count to 2');
            h = await post({ fields: { [field]: 'buy olives' }, checks: [], click: { id: submit, x: 3, y: 3 } });
            check(/>buy olives</.test(h) && new RegExp('name="n' + field + '" value=""').test(h), 'app: typed text and Add task make a list item and clear the field');
            h = await post({ fields: { [field]: 'mend the sail' }, checks: [] });
            check(/>mend the sail</.test(h), 'app: Return in the field submits its form');
            h = await post({ fields: { [field]: '', [menu]: '1' }, checks: [box], event: ['change', box] });
            check(/>Details are shown\.</.test(h) && /name="k\d+" value="1" onclick="pt\(\d+\)" checked/.test(h), 'app: the check box shows the panel and stays checked');
            check(/>Colour: blue</.test(h) && /background:#eaf2ff/.test(h), 'app: the menu changes the text and the page colour');
            h = await post({ fields: { [field]: '', [menu]: '1' }, checks: [], event: ['change', box] });
            check(!/>Details are shown\.</.test(h), 'app: unchecking hides the panel again');
            h = await post({ fields: {}, checks: [], click: { id: route, x: 2, y: 2 } });
            check(/>Route: about</.test(h) && /#\/about$/.test(page.url()), 'app: a scripted link changes the page and the address (' + page.url().slice(-12) + ')');
            const points = await page.evaluate(() => {
                const bar = document.querySelector('.bar');
                bar.addEventListener('click', (e) => { if (e.target === bar) bar.dataset.stray = '1'; });
                return ['reset', 'more'].map((id) => {
                    const el = document.getElementById(id), r = el.getBoundingClientRect();
                    const x = Math.floor(r.width / 2), y = Math.floor(r.height / 2);
                    const at = (dx, dy) => document.elementFromPoint(r.left + dx, r.top + dy);
                    return { x, y, cornerOutside: at(2, 2) === bar, centerInside: at(x, y) === el };
                });
            });
            check(points.every((p) => p.cornerOutside && p.centerInside), 'app: rounded corners hit the bar and centres hit the controls');
            h = await post({ fields: {}, checks: [], click: { id: reset, x: 2, y: 2 } });
            check(/>Count: 2</.test(h) && await page.locator('.bar').getAttribute('data-stray') === null,
                'app: a click outside the rounded control triggers neither the control nor the bar');
            h = await post({ fields: {}, checks: [], click: { id: reset, x: points[0].x, y: points[0].y } });
            check(/>Count: 0</.test(h), 'app: a div with role=button is clicked');
            h = await post({ fields: {}, checks: [], click: { id: more, x: points[1].x, y: points[1].y } });
            check(/>Counter app, more</.test(h), 'app: an element with nothing but a pointer cursor is clicked');
            h = await post({ fields: {}, checks: [], click: { id: 999999, x: 0, y: 0 } });
            check(/>Count: 0</.test(h), 'app: a click on a node that is gone does nothing');
        }
        await page.close();
    }
    await browser.close();
    console.log(failed ? `${failed} check(s) failed` : 'web mirror: all checks passed');
    process.exit(failed ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(2); });
