/* Original offline layouts. The same data exercises a small and a populated page,
 * grid or flex, and four writing systems. All resources are inline. */
'use strict';

const words = {
    en: ['Harbour', 'Open', 'Soundings', 'Silver sail', 'East quay', 'Filter'],
    ru: ['Гавань', 'Открыть', 'Промеры', 'Белый парус', 'Восточный причал', 'Фильтр'],
    ar: ['الميناء', 'افتح', 'الأعماق', 'الشراع الفضي', 'الرصيف الشرقي', 'بحث'],
    ja: ['港の記録', '開く', '水深記録', '銀色の帆', '東側の桟橋', '検索'],
};

const layouts = {
    article: (w,rows) => '<article><h2>'+w[2]+'</h2><p>'+w[3]+' &amp; '+w[4]+'</p><aside>'+rows+'</aside></article>',
    feed: (w,rows) => '<div class="flow">'+rows+'</div><footer>'+w[4]+'</footer>',
    search: (w,rows) => '<form><input type="search" value="'+w[3]+'"><button>'+w[5]+'</button></form><ol><li>'+rows+'</li></ol>',
    table: (w,rows,n) => '<table><caption>'+w[2]+'</caption><tbody>'+Array.from({length:n},(_,i)=>'<tr><th>'+w[3]+i+'</th><td>'+w[4]+i+'</td></tr>').join('')+'</tbody></table>',
    login: (w,rows) => '<form><p>'+w[4]+'</p><input type="text" value="Atlas"><input type="password" value=""><button>'+w[1]+'</button></form>'+rows,
    docs: (w,rows) => '<nav><a href="/contents">'+w[1]+'</a></nav><pre>latitude = 41\nlongitude = 44</pre><aside class="outer"><div class="inner">'+rows+'</div><div style="height:60px"></div></aside>',
    shop: (w,rows) => '<div class="flow">'+rows+'</div><p>'+w[4]+'</p><select><option>10</option><option>20</option></select><button>'+w[1]+'</button>',
    mail: (w,rows) => '<div class="flow"><section><h2>'+w[2]+'</h2>'+rows+'</section><section><textarea rows="2">'+w[4]+'</textarea><button>'+w[1]+'</button></section></div>',
    map: (w,rows) => '<div class="map"><canvas width="96" height="50"></canvas><a style="position:absolute;left:42px;top:10px" href="/pier">'+w[4]+'</a></div>'+rows+'<script>var c=document.querySelector("canvas").getContext("2d"); c.fillStyle="#1d627b"; c.fillRect(0,0,96,50);c.fillStyle="#e6a753";c.fillRect(3,20,90,5);</script>',
    video: (w,rows) => '<figure><video width="140" height="45" preload="none"></video><figcaption>'+w[3]+'</figcaption></figure>'+rows,
    spa: (w,rows) => '<div id="view"></div>'+rows+'<script>var b=document.createElement("button");b.textContent='+JSON.stringify(w[1])+'; document.getElementById("view").appendChild(b);b.onclick=function(){this.textContent+=" !";};</script>',
    components: (w,rows) => '<port-card><span>'+w[4]+'</span></port-card>'+rows+'<script>customElements.define("port-card",class extends HTMLElement{constructor(){super();this.attachShadow({mode:"open"}).innerHTML="<b>Berth 3</b> <slot></slot>";}});</script>',
    overlap: (w,rows) => '<div class="stack"><a href="/under">'+w[3]+'</a><a href="/over">'+w[4]+'</a></div>'+rows,
};
const css = 'html,body{margin:0;background:#fff;color:#182937;font:14px/1.4 Arial,sans-serif}main{padding:12px}' +
    'header{padding:6px 12px;border-bottom:2px solid #789;background:#e0eced}h2,p,figure,pre{margin:4px 0}' +
    'a{color:#154d69}article,section{padding:3px}.row{padding:3px;border-bottom:1px solid #b6c6ca}' +
    '.row b{display:inline-block;background:#d0e1e2;border-radius:4px;box-shadow:rgb(90,100,100) 1px 1px 2px}'+
    '.outer{width:210px;height:48px;overflow:auto}.inner{height:30px;overflow:auto}' +
    '.stack,.map{position:relative;width:150px;height:54px;background:#cfdfdf}' +
    '.map{background-image:linear-gradient(to right,rgb(32,85,120),rgb(130,180,200))}'+
    '.stack a{position:absolute;left:12px;top:10px;width:112px;height:24px;background:#fff}.stack a+a{left:20px;z-index:2}' +
    'table{border-collapse:collapse}td,th{padding:3px;border:1px solid #9ca6ab}form>*{margin:2px}';
function make(kind,lang,count,flow) {
    const w=words[lang], dir=lang==='ar'?'rtl':'ltr';
    const row=i=>'<div class="row"><b>'+w[3]+' '+i+'</b> <a href="/entry/'+i+'">'+w[1]+' '+i+'</a></div>';
    const rows=Array.from({length:count},(_,i)=>row(i+1)).join('');
    const layout=flow==='grid'?'.flow{display:grid;grid-template-columns:repeat(2,1fr);gap:3px}':
        '.flow{display:flex;flex-wrap:wrap;gap:5px}.flow>.row,.flow>section{flex:1 1 43%}';
    const html='<!DOCTYPE html><html lang="'+lang+'" dir="'+dir+'"><meta charset="utf-8"><title>'+w[0]+
        '</title><style>'+css+layout+'</style><header>'+w[0]+'</header><main class="flow"><section><a href="/home">'+w[2]+
        '</a></section><section>'+layouts[kind](w,rows,count)+'</section></main></html>';
    return {id:[kind,lang,count,flow].join('-'),kind,lang,count,flow,html,
        expected:{reading:[w[0],w[2]], links:['/home'], minPixels:80, scrollDepth:kind==='docs' ? 2 : 0}};
}
function all() {
    const cases=[];
    for (const kind of Object.keys(layouts))
        for (const lang of Object.keys(words))
            for (const n of [2,8])
                for (const flow of ['grid','flex'])
                    cases.push(make(kind,lang,n,flow));
    return cases;
}
module.exports={all};
