/* Runs inside the existing mirror test launcher. All browser requests are
 * intercepted in a fresh context; fixtures and expectations are original. */
'use strict';
const fs=require('fs'), path=require('path');
const cases=require('../tests/antikythera/corpus/pages').all;
const clean=s=>s.normalize('NFC').replace(/\s+/gu,'');
/* One reading item per laid-out text node, in composed DOM order.
 * A repeated item must be present a corresponding number of times. */
function describeSource() {
    const texts=[], links=[], controls=[], positions=[];
    let depth=0;
    function visit(e,scroll) {
        if (e.nodeType===3) {
            const r=document.createRange(); r.selectNodeContents(e);
            if (e.nodeValue.trim() && r.getClientRects().length) texts.push(e.nodeValue);
            return;
        }
        if (e.nodeType!==1 || /^(HEAD|SCRIPT|STYLE|TEMPLATE)$/.test(e.tagName)) return;
        const cs=getComputedStyle(e);
        if(cs.display==='none'||cs.visibility!=='visible'||cs.opacity==='0') return;
        const isLink=e.matches('a[href]'), isControl=e.matches('button,input:not([type=hidden]),textarea,select');
        if (isLink) links.push(e.href);
        if (isControl || isLink) {
            const r=e.getBoundingClientRect();
            const x=r.x+r.width/2,y=r.y+r.height/2;
            const hit=document.elementFromPoint(x,y);
            const id=window.__antikythera.ids.get(e);
            if(isControl) controls.push(e.tagName==='BUTTON'?'c'+id:(/^(checkbox|radio)$/.test(e.type)?'k':'n')+id);
            if(hit && (hit===e||e.contains(hit))) positions.push({x,y,key:isLink?e.href:controls[controls.length-1]});
        }
        if((/auto|scroll/.test(cs.overflowY)&&e.scrollHeight>e.clientHeight+1)||(/auto|scroll/.test(cs.overflowX)&&e.scrollWidth>e.clientWidth+1)) ++scroll;
        depth=Math.max(depth,scroll);
        if(e.matches('textarea,select')) return;
        const kids=e.tagName==='SLOT' && e.assignedNodes().length ? e.assignedNodes() : (e.shadowRoot||e).childNodes;
        for(const k of kids) visit(k,scroll);
    }
    visit(document.body,0); return {texts,links,controls,positions,depth};
}
function describeGuest(pos) {
    const root=document.getElementById('pt');
    const text=Array.from(root.querySelectorAll('span[w]'),e=>e.textContent).join('');
    const controls=Array.from(root.querySelectorAll('input,textarea,select'),e=>e.name);
    const links=Array.from(root.querySelectorAll('a[href]'),e=>e.href);
    const hits=pos.map(p=>{ const e=document.elementFromPoint(p.x,p.y); const item=e&&e.closest('a,input,textarea,select'); return !!item && (item.href||item.name)===p.key; });
    let depth=0;
    for(const e of root.querySelectorAll('div')) {
        let n=0;
        for(let p=e;p&&p!==root;p=p.parentElement) {
            const s=getComputedStyle(p);
            if((/auto|scroll/.test(s.overflowY)&&p.scrollHeight>p.clientHeight+1)||(/auto|scroll/.test(s.overflowX)&&p.scrollWidth>p.clientWidth+1)) n++;
        }
        depth=Math.max(depth,n);
    }
    return {text,controls,links,hits,depth};
}
function measure(src,dst,expect) {
    const flat=clean(dst.text), list=src.texts.map(clean).filter(Boolean), used=new Map();
    let chars=0, total=0;
    const ends=[0]; // Earliest guest offset after k original items, skipping displaced items.
    for(const t of list) {
        total+=Array.from(t).length;
        const next=flat.indexOf(t,used.get(t)||0);
        if(next!==-1){chars+=Array.from(t).length;used.set(t,next+t.length);}
        for(let k=ends.length-1;k>=0;k--){
            const position=flat.indexOf(t,ends[k]);
            if(position>=0) ends[k+1]=Math.min(ends[k+1]??Infinity,position+t.length);
        }
    }
    const items=(a,b)=> {
        const remaining=b.slice(); let found=0;
        for(const i of a){const n=remaining.indexOf(i);if(n!==-1){found++;remaining.splice(n,1);}}
        return [found,a.length];
    };
    const marks=expect.reading.map(clean);
    let orderedAt=0;
    const markers=marks.every(t=>{const i=flat.indexOf(t,orderedAt);orderedAt=i+t.length;return i>=0;});
    const names=expect.links.every(h=>dst.links.includes(new URL(h,'http://fixture.test/').href));
    return {text:[chars,total],read:[ends.length-1,list.length],links:items(src.links,dst.links),controls:items(src.controls,dst.controls),
        hits:[dst.hits.filter(Boolean).length,src.positions.length],scroll:[dst.depth,src.depth],markers,names};
}
function pixels(a,b) {
    const w=Math.max(a.info.width,b.info.width), h=Math.max(a.info.height,b.info.height);
    let bad=0,paint=0;
    for(let y=0;y<h;y++)for(let x=0;x<w;x++){
        const i=3*(y*a.info.width+x), j=3*(y*b.info.width+x);
        if (x>=a.info.width||x>=b.info.width||y>=a.info.height||y>=b.info.height){bad++;paint++;continue;}
        let d=0,white=0;
        for(let c=0;c<3;c++){d+=Math.abs(a.data[i+c]-b.data[j+c]);white+=510-a.data[i+c]-b.data[j+c];}
        if (white>24) paint++;
        if (d>96) bad++;
    }
    return {pixels:100*(1-bad/(w*h)),ink:paint?100*(1-bad/paint):100};
}
function fraction(v){return v[1]?v[0]/v[1]:1;}
function regress(old,cur,tol) {
    const worse=[];
    if(cur.pixels+tol<old.pixels || cur.ink+tol<old.ink) worse.push('pixels');
    for(const k of ['text','links','controls','read','hits']) if(fraction(cur[k])+1e-8<fraction(old[k])) worse.push(k);
    if(cur.scroll[0]!==cur.scroll[1] && old.scroll[0]===old.scroll[1]) worse.push('scroll');
    return worse;
}
function compareSets(old,rows,tol) {
    const previous=new Map(old.map(x=>[x.id,x]));
    const errors=[];
    for(const row of rows){
        const ref=previous.get(row.id);
        if(!ref){errors.push(row.id+' missing baseline');continue;}
        previous.delete(row.id);
        for(const reason of regress(ref,row,tol)) errors.push(row.id+' '+reason);
    }
    for(const id of previous.keys()) errors.push(id+' missing current case');
    return errors;
}
function checks() {
    const assert=require('assert/strict');
    const exp={reading:['one','two'],links:['/a']};
    const src={texts:['one','two','two'],links:['http://fixture.test/a'],controls:['c2'],positions:[{},{}],depth:2};
    const dst={text:'one two two',links:src.links,controls:['c2'],hits:[true,true],depth:2};
    const base={id:'probe',...measure(src,dst,exp),pixels:99,ink:98};
    assert.deepEqual(base.text,[9,9]);assert.deepEqual(base.read,[3,3]);assert(base.markers&&base.names);
    for(const [edit,expected] of [[{text:'two one'},'text'],[{text:'twotwoone'},'read'],[{links:[]},'links'],[{controls:[]},'controls'],[{hits:[false,true]},'hits'],[{depth:1},'scroll']]) {
        const next={...base,...measure(src,{...dst,...edit},exp)};assert(regress(base,next,1).includes(expected));
    }
    assert(regress(base,{...base,pixels:95},1).includes('pixels'));
    assert(compareSets([base],[],1).length===1);
}
async function run(browser,helpers,dir,prior) {
    checks();
    const {mirror,client,GIF,sharp,shot,snap}=helpers;
    const context=await browser.newContext({viewport:{width:560,height:320},serviceWorkers:'block'});
    const source=await context.newPage(), guest=await context.newPage(), rows=[];
    let original='',snapshot='',rasters={},foreign=0;
    await context.route('**/*',r=>{
        const u=new URL(r.request().url());
        if(u.origin!=='http://fixture.test'){foreign++;return r.abort();}
        if(u.pathname==='/source')return r.fulfill({contentType:'text/html; charset=utf-8',body:original});
        if(u.pathname==='/guest')return r.fulfill({contentType:'text/html; charset=utf-8',body:snapshot});
        if(u.pathname==='/_pt/client.js')return r.fulfill({contentType:'text/javascript',body:client});
        if(u.pathname==='/_pt/t.gif'||u.pathname==='/_pt/play.gif')return r.fulfill({contentType:'image/gif',body:GIF});
        const m=/^\/_pt\/r\/[^/]+\/\d+\/(\d+)\.png$/.exec(u.pathname);
        if(m && rasters[m[1]])return r.fulfill({contentType:'image/png',body:rasters[m[1]]});
        return r.fulfill({status:404,body:''});
    });
    fs.mkdirSync(dir,{recursive:true});
    const errors=[];
    const selected=process.argv.indexOf('--case');
    const fixtures=cases().filter(c=>selected<0||c.id===process.argv[selected+1]);
    if (!fixtures.length) throw Error('unknown corpus id');
    if(process.argv.includes('--export-pages')) for(const c of fixtures){
        const where=path.join(dir,'pages',c.id);fs.mkdirSync(where,{recursive:true});
        fs.writeFileSync(path.join(where,'index.html'),c.html);
        fs.writeFileSync(path.join(where,'expect.json'),JSON.stringify(c.expected,null,2)+'\n');
    }
    try {
        for(const c of fixtures) {
            original=c.html;
            await source.goto('http://fixture.test/source');
            await source.addScriptTag({content:mirror});
            const a=await shot(source);
            for(const profile of [-1,0,2]) {
                const t=performance.now();const {s,rs}=await snap(source,profile,1);
                const ms=performance.now()-t;
                snapshot=s.html;rasters=rs;
                await guest.goto('http://fixture.test/guest');
                const src=await source.evaluate(describeSource);
                const dst=await guest.evaluate(describeGuest,src.positions);
                const row={id:c.id+'/'+profile,kind:c.kind,profile,bytes:Buffer.byteLength(s.html),ms,
                    ...pixels(a,await shot(guest)),...measure(src,dst,c.expected)};
                if (profile===-1 && c.id==='map-en-2-grid') {
                    const ids=await source.evaluate(()=>['.map','.row b'].map(q=>window.__antikythera.ids.get(document.querySelector(q))));
                    if (!ids.every(id=>rs[id])) errors.push(row.id+' missing native decoration PNG');
                    else {
                        const strip=await sharp(rs[ids[0]]).ensureAlpha().raw().toBuffer({resolveWithObject:true});
                        const badge=await sharp(rs[ids[1]]).ensureAlpha().raw().toBuffer({resolveWithObject:true});
                        if (strip.info.height!==1 || strip.info.width<100 || strip.data[0]+60>=strip.data[strip.data.length-4]) errors.push(row.id+' incorrect gradient strip');
                        if (badge.data[3]!==0 || !badge.data.some((v,i)=>i%4===3&&v>0&&v<255)) errors.push(row.id+' missing rounded mask or shadow');
                    }
                }
                if(!row.markers || !row.names || row.pixels<c.expected.minPixels || src.depth<c.expected.scrollDepth || dst.depth!==src.depth)
                    errors.push(row.id+' expectation failure: '+JSON.stringify({markers:row.markers,links:row.names,pixels:row.pixels,srcDepth:src.depth}));
                rows.push(row);
            }
        }
    } finally {await context.close();}
    const meta={schema:1,browser:browser.version(),platform:process.platform,viewport:[560,320],fixtures:fixtures.length,foreign,rows};
    fs.writeFileSync(path.join(dir,'corpus.json'),JSON.stringify(meta)+'\n');
    if(foreign) errors.push('unlisted external resources: '+foreign);
    if(prior) {
        const ref=JSON.parse(fs.readFileSync(prior,'utf8'));
        if(ref.schema!==meta.schema || ref.browser!==meta.browser || ref.platform!==meta.platform || String(ref.viewport)!==String(meta.viewport))
            errors.push('incompatible baseline engine, platform, viewport or schema');
        else errors.push(...compareSets(ref.rows,rows,1));
    }
    const lines=['kind\tcases\tmin_pixels_pct\tmin_ink_pct\ttext_pct\tlink_pct\tcontrol_pct\tread_order_pct\thit_pct\tscroll_mismatch\tmean_bytes\tmedian_ms'];
    for(const kind of new Set(rows.map(x=>x.kind))){
        const a=rows.filter(x=>x.kind===kind);
        const rate=k=>{const n=a.reduce((v,x)=>v+x[k][1],0);return n?(100*a.reduce((v,x)=>v+x[k][0],0)/n).toFixed(2):'n/a';};
        const times=a.map(r=>r.ms).sort((a,b)=>a-b);
        lines.push([kind,a.length,Math.min(...a.map(x=>x.pixels)).toFixed(2),Math.min(...a.map(x=>x.ink)).toFixed(2),...['text','links','controls','read','hits'].map(rate),
            a.filter(x=>x.scroll[0]!==x.scroll[1]).length,Math.round(a.reduce((v,x)=>v+x.bytes,0)/a.length),times[Math.floor(times.length/2)].toFixed(2)].join('\t'));
    }
    fs.writeFileSync(path.join(dir,'classes.tsv'),lines.join('\n')+'\n');
    console.log(fixtures.length+' authored variants, '+rows.length+' rendered profiles, '+foreign+' outside requests');
    for(const e of errors.slice(0,12))console.error(e);
    if(errors.length)throw Error(errors.length+' corpus regressions or failed expectations');
}
module.exports={run,checks,compareSets};
