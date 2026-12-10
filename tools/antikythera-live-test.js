#!/usr/bin/env node
/* Offline two-browser contract: the host keeps the site, the guest only sees rendered HTML and XML. */
'use strict';
const fs=require('fs'), path=require('path'), assert=require('assert'), {chromium}=require('playwright');
const root=path.resolve(__dirname,'..');
const src=n=>fs.readFileSync(path.join(root,'src/antikythera',n+'.js'),'utf8');
(async()=>{
    const browser=await chromium.launch({executablePath:process.env.PT_CHROME});
    try {
        const host=await browser.newPage({viewport:{width:800,height:600}});
        const guest=await browser.newPage({viewport:{width:800,height:600}});
        const frames=process.argv.includes('--frame'), stress=process.argv.includes('--jitter');
        let seed=0xace5;
        function jitter(max) {seed=(Math.imul(seed,1664525)+1013904223)>>>0;return seed%max;}
        const wait=ms=>new Promise(resolve=>setTimeout(resolve,ms));
        if (frames) await guest.addInitScript(()=>{window.XMLHttpRequest=undefined;});
        const source='<title>Desk</title><button id="inc">Add</button><input id="query"><div id="rows">First</div>'+
                     '<script>var draws=0;inc.onclick=function(){rows.appendChild(document.createElement("p")).textContent="Added "+(++draws)};query.oninput=function(){rows.textContent="Search "+query.value}</script>';
        await host.route('**/*',r=>r.abort());
        await host.setContent(source);await host.addScriptTag({content:src('mirror')});
        const auth='a'.repeat(32), sid='1234567890abcdef', gen=4;
        const snapshot=await host.evaluate(o=>__antikythera.snapshot(o),{auth,sid,gen,profile:2});
        let renders=0, polls=0, held, hold=false, release, duplicate, external=0;
        const history=[];
        const data=x=>({auth:x.get('auth'),g:+x.get('g'),rev:+x.get('rev'),op:+x.get('op'),seq:+x.get('seq'),node:+x.get('node'),fields:{},checks:[]});
        await guest.route('**/*',async r=>{
            const url=new URL(r.request().url());
            if (url.hostname!=='mirror.test') {external++;return r.abort();}
            if (url.pathname==='/') {renders++;return r.fulfill({contentType:'text/html',body:snapshot.html});}
            if (url.pathname==='/_pt/client.js') return r.fulfill({contentType:'text/javascript',body:src('client')});
            if (url.pathname==='/_pt/t.gif') return r.fulfill({contentType:'image/gif',body:Buffer.from('R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7','base64')});
            assert.equal(url.pathname,'/_pt/l/'+sid);
            const params=new URLSearchParams(r.request().postData()), p=data(params);
            for (const [k,v] of params) {
                if (/^n\d+$/.test(k)) p.fields[k.slice(1)]=v;
                if (/^k\d+$/.test(k)) p.checks.push(+k.slice(1));
                const c=/^c(\d+)\.([xy])$/.exec(k);
                if(c){p.click=p.click||{id:+c[1]};p.click[c[2]]=+v;}
            }
            let xml=await host.evaluate(v=>__antikythera.liveUpdate(v),p); polls++; history.push([p.op,p.seq,p.rev,xml && xml.slice(0,62),hold]);
            if (p.op===1) duplicate=await host.evaluate(v=>__antikythera.update(v),p);
            if (hold && !p.op && xml) {hold=false;held=true;await new Promise(resolve=>{release=resolve;});}
            if (stress) await wait(20+jitter(300));
            if (frames && xml!==null) {
                assert.equal(url.search,'?frame=1');
                return r.fulfill({contentType:'text/html; charset=utf-8',body:'<textarea id="pt-packet">'+xml.replace(/&/g,'&amp;').replace(/</g,'&lt;')+'</textarea>'});
            }
            return r.fulfill({status:xml===null?403:xml?200:204,contentType:'application/xml',body:xml||''});
        });
        await guest.goto('http://mirror.test/');
        await host.evaluate(()=>{document.querySelector('#rows').textContent='Tick';});
        await guest.getByText('Tick',{exact:true}).waitFor();
        await guest.locator('input[type=image]').first().click();
        await guest.getByText('Added 1',{exact:true}).waitFor();
        assert.equal(await host.evaluate(()=>draws),1);assert(duplicate!==null);
        await guest.mouse.move(770,560);
        const idle=Date.now()+6000;
        while (Date.now()<idle && !history.some((entry,i)=>i>1 && entry[0]===0 && !entry[3])) await new Promise(r=>setTimeout(r,20));
        hold=true;
        await host.evaluate(()=>{document.querySelector('#rows').textContent='Tick 2';});
        const until=Date.now()+5000;while(!held && Date.now()<until) await new Promise(r=>setTimeout(r,15));
        assert(held,'poll held before guest edit: '+JSON.stringify(history));
        const field=guest.locator('input[type=text]').first();await field.fill('sailing');release();
        await guest.getByText('Search sailing',{exact:true}).waitFor();
        assert.equal(await field.inputValue(),'sailing');assert.equal(renders,1);assert.equal(external,0);
        await field.blur();
        await host.evaluate(()=>{
            const svg=document.createElementNS('http://www.w3.org/2000/svg','svg');
            svg.setAttribute('width','24');svg.setAttribute('height','24');
            const square=document.createElementNS(svg.namespaceURI,'rect');
            for (const [k,v] of Object.entries({width:'24',height:'24',fill:'red'})) square.setAttribute(k,v);
            svg.appendChild(square);document.body.appendChild(svg);
        });
        async function waitPixel(r,g) {
            await guest.waitForFunction(([r,g])=>{
                const img=document.querySelector('#pt img[src^="data:image/png"]');
                if (!img || !img.complete || !img.naturalWidth) return false;
                const c=document.createElement('canvas').getContext('2d');
                c.drawImage(img,0,0);const p=c.getImageData(3,3,1,1).data;
                return p[0]===r && p[1]===g && p[3]===255;
            },[r,g],{timeout:7000});
        }
        await waitPixel(255,0);
        await host.evaluate(()=>document.querySelector('rect').setAttribute('fill','lime'));
        await waitPixel(0,255);
        assert.equal(renders,1);
        if (stress) {
            const typed=guest.locator('input[type=text]').first();
            let expected='';
            for (let i=0;i<32;i++) {
                expected+='A<&>ёZ'.charAt(i%6);
                await typed.fill(expected);
                await host.evaluate(n=>{document.title='Tide '+n;},i);
                await wait(70+jitter(400));
                assert.equal(await typed.inputValue(),expected,'concurrent edit '+i);
            }
            await guest.getByText('Search '+expected,{exact:true}).waitFor();
            assert.equal(await host.locator('#query').inputValue(),expected);
            assert.equal(await typed.inputValue(),expected);
            assert.equal(renders,1);
            console.log('PASS 32 interleaved edits with bounded response jitter, XML punctuation and Cyrillic');
        }
        assert.equal(await host.evaluate(({gen,auth})=>__antikythera.update({g:gen+1,auth,rev:0}),{gen,auth}),null);
        assert.equal(await host.evaluate(({gen})=>__antikythera.update({g:gen,auth:'',rev:0}),{gen}),null);
        console.log((frames?'PASS iframe':'PASS XHR')+', one guest document, mutation, button, duplicate, in-flight edit, live search, inserted and recolored SVG pixels, stale generation and key. Polls:',polls);
    } finally {await browser.close();}
})().catch(e=>{console.error(e);process.exitCode=1;});
