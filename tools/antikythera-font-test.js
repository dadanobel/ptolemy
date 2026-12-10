/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Called by antikythera-test.js --fonts on the Mac. All fixtures stay offline. */
'use strict';
const assert = require('node:assert/strict');
const cp = require('node:child_process'), fs = require('node:fs'), os = require('node:os'), path = require('node:path');

module.exports = async function (root, browser, mirror) {
    const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'pt-webfont-')), page = await browser.newPage();
    const tool = path.join(temp, 'subset'), htmlTool = path.join(temp, 'html');
    function run(exe, argv, input) {
        return cp.execFileSync(exe, argv, {cwd:root, input:input, maxBuffer:8 << 20});
    }
    try {
        const common = ['-O1','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','src/antikythera/font.c',
            '-framework','CoreText','-framework','CoreGraphics','-framework','CoreFoundation'];
        run('clang', common.concat(['tests/antikythera/font-tool.c','-o',tool]));
        run('clang', common.concat(['-fobjc-arc','src/antikythera/font-html.m','tests/antikythera/font-html.m',
            '-framework','Foundation','-o',htmlTool]));
        run('python3',['tests/antikythera/font-fixture.py',temp]);
        process.stdout.write(run('python3',['tests/antikythera/font-verify.py',temp,tool]));
        await page.route(/^https?:/, route => route.abort());
        async function row(specimen, profile) {
            const raw = fs.readFileSync(path.join(temp, specimen));
            const ext = specimen.split('.').pop(), mime = 'font/' + ext;
            const html = '<style>@font-face{font-family:TestGlyph;src:url(data:' + mime + ';base64,' + raw.toString('base64') +
                ')}p{font:36px TestGlyph,serif}</style><p>A&#xe000;</p>';
            await page.setContent(html);
            await page.evaluate(() => document.fonts.ready);
            await page.addScriptTag({content:mirror});
            return page.evaluate(p => window.__antikythera.snapshot({sid:'test',gen:1,profile:p}), profile);
        }
        async function ink(name) {
            return page.evaluate(family => {
                const c=document.createElement('canvas'); c.width=96; c.height=52;
                const ctx=c.getContext('2d'); ctx.font='36px ' + family;
                ctx.fillText('A\ue000',0,40);
                return [ctx.measureText('A\ue000').width,c.toDataURL()];
            }, name);
        }
        let reference;
        for (const specimen of ['sample.ttf','sample.woff','sample.woff2','transformed.woff2']) {
            const s = await row(specimen,2);
            assert.equal(s.fonts.length,1);
            assert.equal(s.fonts[0].chars,'A\ue000');
            const before=await ink('TestGlyph');
            if (reference) assert.deepEqual(before,reference); else reference=before;
            const recorded=run(htmlTool,[],JSON.stringify(s)).toString();
            assert.match(recorded,/@font-face\{font-family:PTWebFace1/);
            await page.setContent(recorded);
            await page.evaluate(() => document.fonts.ready);
            assert(await page.evaluate(() => Array.from(document.fonts).some(f => f.family==='PTWebFace1' && f.status==='loaded')));
            assert.deepEqual(await ink('PTWebFace1'),before);
            assert.equal(await page.locator('#pt').textContent(),'A\ue000');
        }
        await row('sample.ttf',2);
        const saved=await page.evaluate(() => {
            const p=document.querySelector('p'), style=document.querySelector('style');
            style.textContent += style.textContent.split('p{')[0].replace('font-family:TestGlyph','font-family:Second');
            const other=p.cloneNode(); other.style.fontFamily='Second,serif'; other.textContent='A';
            other.id='second'; p.id='first'; p.after(other); void other.offsetWidth;
            return style.textContent;
        });
        await page.evaluate(()=>document.fonts.ready);
        const initial=await page.evaluate(()=>window.__antikythera.snapshot({sid:'live-font',gen:1,profile:2}));
        assert.deepEqual(initial.fonts.map(f=>f.chars),['A\ue000','A']);
        const guest=await browser.newPage();
        try {
            await guest.route(/^https?:/,route=>route.abort());
            await guest.setContent(run(htmlTool,[],JSON.stringify(initial)).toString());
            await guest.addScriptTag({content:fs.readFileSync(path.join(root,'src/antikythera/client.js'),'utf8')});
            const fixed=await guest.locator('#pt-fonts').textContent();
            assert.match(fixed,/@font-face/);
            assert.equal(await guest.evaluate(()=>document.querySelectorAll('style')[1].id),'pt-fonts');
            const replacement=fs.readFileSync(path.join(temp,'sample.woff')).toString('base64');
            let rev=0;
            for (const [step,expected] of [
                    ['paint',[1,2]],['reorder',[2,1]],['uncovered',[2,0]],['source',[2,0]],['restore',[2,1]]]) {
                await page.evaluate(async({step,saved,replacement})=>{
                    const first=document.getElementById('first'), second=document.getElementById('second');
                    const style=document.querySelector('style');
                    if (step==='paint') first.style.color='rgb(20,80,120)';
                    if (step==='reorder') first.before(second);
                    if (step==='uncovered') first.textContent='B';
                    if (step==='source') {
                        first.textContent='A'; style.textContent=saved.replace(/font\/ttf;base64,[^)]*/, 'font/woff;base64,'+replacement);
                    }
                    if (step==='restore') style.textContent=saved;
                    void first.offsetWidth; await document.fonts.ready;
                },{step,saved,replacement});
                const xml=await page.evaluate(rev=>window.__antikythera.poll(rev,1),rev++);
                assert.match(xml,/^<update /);
                assert(await guest.evaluate(xml=>ptapply(document.getElementById('ptf'),
                    ptpacket(xml),false),xml));
                const ids=await guest.locator('#pt span').evaluateAll(els=>els.map(el=>
                    +(getComputedStyle(el).fontFamily.match(/PTWebFace(\d+)/)||[0,0])[1]));
                assert.deepEqual(ids,expected,step);
                assert.equal(await guest.locator('#pt-fonts').textContent(),fixed,step);
            }
            console.log('PASS live: independent font sheet survives CSS updates, aliases survive reorder, new glyphs and changed sources fall back.');
        } finally {await guest.close();}
        const full=await row('sample.ttf',2);
        full.html='я'.repeat(((8 << 20) - Buffer.byteLength(full.html) - 18) >> 1) + full.html;
        assert.equal(run(htmlTool,[],JSON.stringify(full)).toString(),full.html);
        const legacy=await row('sample.woff',0);
        assert.equal(legacy.fonts.length,0); assert(!legacy.html.includes('PTWebFace'));
        const denied=await row('restricted.ttf',2);
        assert(!run(htmlTool,[],JSON.stringify(denied)).toString().includes('@font-face'));
        console.log('PASS: all three embedded formats in real source and recorded DOM; icon pixels, advance and text equal; old profile and restricted face fall back.');
    } finally {
        await page.close(); fs.rmSync(temp,{recursive:true,force:true});
    }
};
