/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Original DOM fixture with inline clips; no network resources. */
'use strict';
const fs = require('fs'), path = require('path'), assert = require('assert');
const { chromium } = require('playwright');
(async function () {
    const browser = await chromium.launch({executablePath:process.env.PT_CHROME});
    try {
        const page = await browser.newPage();
        await page.route(/^https?:/, route => route.abort());
        const raw = fs.readFileSync(process.argv[2]).toString('base64');
        const src = 'data:video/mp4;base64,' + raw;
        await page.setContent('<body>' + ('<video width="60" height="60" src="' + src + '"></video>').repeat(3) +
            '<video width="60" height="60" src="blob:null/unavailable"></video>');
        await page.addScriptTag({path:path.resolve(__dirname,'../../src/antikythera/mirror.js')});
        for (const profile of [-1, 0, 1, 2]) {
            const result = await page.evaluate(profile => __antikythera.snapshot({sid:'a23',gen:5,profile}),profile);
            assert.strictEqual(result.movies.length,2);
            for (const clip of result.movies) {
                assert.strictEqual(clip.bytes,raw);
                const url='/_pt/m/a23/5/'+clip.id;
                assert(result.html.includes((profile > 0 ? '<video src="' : '<a href="') + url + '"'));
            }
            if (profile <= 0) assert.strictEqual((result.html.match(/>Play<\/a>/g)||[]).length,2);
            assert.strictEqual((result.html.match(/\/_pt\/m\//g)||[]).length,2);
            assert(!result.html.includes('base64,'+raw));
            assert(!result.html.includes('blob:null'));
        }
        console.log('PASS: real DOM captures two visible inline clips, all four guest profiles, no raw data or blob URLs in markup');
    } finally { await browser.close(); }
})().catch(error => { console.error(error);process.exitCode=1; });
