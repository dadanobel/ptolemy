/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Antikythera, the old browser's half (JavaScript 1.5, nothing newer: Safari 2 and Internet Explorer 5 for Mac run it).
 * The page works without it; with it a post carries the scroll position back, each line of text is fitted to the width
 * it has on the Mac, and the Mac learns the window's width. */
function ptpos(f) {
    var d = document.documentElement, b = document.body;
    f.sx.value = window.pageXOffset || (d && d.scrollLeft) || (b && b.scrollLeft) || 0;
    f.sy.value = window.pageYOffset || (d && d.scrollTop) || (b && b.scrollTop) || 0;
}
/* a control changed (a check box, a menu): the form goes at once, saying which */
function pt(n) {
    var f = document.getElementById('ptf');
    f.e.value = 'change:' + n;
    ptpos(f);
    if (f.ptaction) f.ptaction(); else f.submit();
}
/* Each line was measured with the Mac's font; this browser's font may run wider or narrower. Squeeze or stretch the
 * line to the Mac's width (a transform where the browser has one, else whole pixels between letters). */
function ptfit() {
    var p = document.getElementById('pt'), s = p ? p.getElementsByTagName('span') : [], n = s.length, i, w, t, k, d = [];
    for (i = 0; i < n; i++) {
        w = s[i].getAttribute('w');
        d[i] = w ? s[i].offsetWidth - w : 0;
    }
    for (i = 0; i < n; i++) {
        if (d[i] < 2 && d[i] > -2)
            continue;
        w = s[i].offsetWidth - d[i];
        t = s[i].firstChild && s[i].firstChild.nodeValue ? s[i].firstChild.nodeValue.length : 0;
        if (!w || t < 2)
            continue;
        k = w / (w + d[i]);
        if (typeof s[i].style.webkitTransform == 'string' && k > 0.5 && k < 1.8) {
            s[i].style.webkitTransformOrigin = '0 0';
            s[i].style.webkitTransform = 'scaleX(' + k + ')';
        } else if (d[i] >= t || d[i] <= -t)
            s[i].style.letterSpacing = (d[i] > 0 ? Math.ceil(-d[i] / t) : Math.floor(-d[i] / t)) + 'px';
    }
}
/* width: the window width the Mac laid the page out for; x, y: where the window was scrolled before the post */
function ptstart(width, x, y) {
    var f = document.getElementById('ptf'), d = document.documentElement, w;
    if (f)
        f.onsubmit = function () {
            ptpos(f);
            return true;
        };
    w = window.innerWidth || (d && d.clientWidth) || (document.body && document.body.clientWidth) || 0;
    if (f && f.elements.width && w >= 240 && w <= 8192 && (w > width + 40 || w < width - 40)) {
        f.elements.width.value = w;
        f.submit();
        return;
    }
    ptfit();
    if (f && f.elements.auth && f.elements.auth.value && typeof encodeURIComponent === 'function' && typeof decodeURIComponent === 'function') ptlive(f);
    if (x || y)
        window.scrollTo(x, y);
}

/* XHR-capable clients update only the changed range of laid-out boxes. Native forms work without XHR. */
function ptediting(f) {
    var i, e, j;
    for (i=0;i<f.elements.length;i++) {
        e=f.elements[i];
        if (!/^[nk][0-9]+$/.test(e.name)) continue;
        if (document.activeElement===e) return true;
        if (e.options) {
            for (j=0;j<e.options.length;j++) if (e.options[j].selected!==e.options[j].defaultSelected) return true;
        } else if (e.type==='checkbox' || e.type==='radio') {
            if (e.checked!==e.defaultChecked) return true;
        } else if (e.value!==e.defaultValue) return true;
    }
    return false;
}
/* The host produces this fixed XML grammar. Both transports use the same decoder, including guests without XML DOM. */
function ptpacket(text) {
    function decode(value) {
        var entities={amp:'&',lt:'<',gt:'>',quot:'"'};
        return value.replace(/&(amp|lt|gt|quot);/g,function(_,key){return entities[key];});
    }
    var nav=/^<navigate>([^<]*)<\/navigate>$/.exec(text);
    if (nav) return {url:decode(nav[1])};
    var m=/^<update base="(\d+)" rev="(\d+)" at="(\d+)" remove="(\d+)"><html>([^<]*)<\/html><title>([^<]*)<\/title>(?:<css>([^<]*)<\/css>)?<\/update>$/.exec(text);
    if (!m) return null;
    return {base:+m[1],rev:+m[2],at:+m[3],remove:+m[4],html:decode(m[5]),title:decode(m[6]),css:typeof m[7]==='string'?decode(m[7]):null};
}
function ptapply(f, u, acceptEdit, keep) {
    var p=document.getElementById('pt'), i, kids=[], el, box, right, s;
    if (!u || !p || (!acceptEdit && ptediting(f))) return false;
    var rev=+f.elements.rev.value, next=u.rev, at=u.at, remove=u.remove;
    if (u.base!==rev || next!==rev+1 || at<0 || remove<0) return false;
    for (el=p.firstChild;el;el=el.nextSibling) if (el.nodeType===1) kids[kids.length]=el;
    if (at+remove>kids.length) return false;
    function inside(parent,child) {
        while (child && child!==parent) child=child.parentNode;
        return child===parent;
    }
    var html=u.html, css=u.css, title=u.title;
    box=document.createElement('div'); box.innerHTML=html;
    if (keep) {
        /* A remote removal must not discard a concurrent edit. Leave the current revision visible in that case. */
        var name, old, j, found, fields=box.getElementsByTagName('*');
        for (name in keep) {
            old=f.elements[name]; found=false;
            for (j=0;j<fields.length;j++) if (fields[j].name===name) found=true;
            if (!old || found) continue;
            for (j=0;j<remove;j++) if (inside(kids[at+j],old)) return false;
        }
    }
    right=kids[at+remove] || null;
    for (i=0;i<remove;i++) p.removeChild(kids[at+i]);
    while (box.firstChild) p.insertBefore(box.firstChild,right);
    if (css!==null) {
        s=document.getElementsByTagName('style')[0];
        if (s.styleSheet) s.styleSheet.cssText=css;
        else {while (s.firstChild) s.removeChild(s.firstChild); s.appendChild(document.createTextNode(css));}
    }
    document.title=title; f.elements.rev.value=next; ptfit(); return true;
}
/* Tasman has forms and frames even when it has no XMLHttpRequest or XML parser. The capability stays in the POST body. */
function ptframe(path, body, done) {
    var frame=document.createElement('iframe'), form=document.createElement('form');
    var name='ptreply'+String(new Date().getTime()), pairs=body.split('&'), i, eq, field, timer, finished=false;
    function finish(status,text) {
        if (finished) return;
        finished=true; clearTimeout(timer);
        frame.onload=null;
        if (form.parentNode) form.parentNode.removeChild(form);
        if (frame.parentNode) frame.parentNode.removeChild(frame);
        done(status,text);
    }
    frame.name=name; frame.id=name; frame.style.display='none';
    form.method='post'; form.target=name; form.action=path+'?frame=1'; form.style.display='none';
    if (form.setAttribute) form.setAttribute('accept-charset','UTF-8');
    for (i=0;i<pairs.length;i++) {
        eq=pairs[i].indexOf('=');
        field=document.createElement('input');field.type='hidden';
        field.name=decodeURIComponent(pairs[i].slice(0,eq));field.value=decodeURIComponent(pairs[i].slice(eq+1));
        form.appendChild(field);
    }
    frame.onload=function () {
        try {
            var d=frame.contentDocument || window.frames[name].document;
            var packet=d && d.getElementById('pt-packet');
            if (packet) finish(packet.value?200:204,packet.value);
        } catch(ignored) {}
    };
    timer=window.setTimeout(function(){finish(0,'');},12000);
    document.body.appendChild(frame); document.body.appendChild(form); form.submit();
}
function ptlive(f) {
    var path=f.getAttribute('action').replace('/_pt/f/','/_pt/l/');
    var busy=false, timer=0, sequence=0, queued=null, click=null, stopped=false, editTimer=0;
    function nativeForm() { f.ptaction=null; f.submit(); }
    function later() { clearTimeout(timer); if (!stopped) timer=window.setTimeout(poll,1000); }
    function values() {
        var v={}, i,e;
        for (i=0;i<f.elements.length;i++) {
            e=f.elements[i];
            if (/^[nk][0-9]+$/.test(e.name)) v[e.name]=/^k/.test(e.name) ? e.checked : e.value;
        }
        return v;
    }
    function send(action) {
        if (action && (action.op===3 || action.op===4) && ptediting(f)) return;
        if (stopped) { if (action && action.op===1) nativeForm(); return; }
        if (busy) {
            if (action && (!queued || queued.op!==1)) queued=action;
            return;
        }
        if (!action && ptediting(f)) {later(); return;}
        var before=values(), parts=[], i, k, e, active=document.activeElement, selection=null;
        function add(name,val) {parts[parts.length]=encodeURIComponent(name)+'='+encodeURIComponent(val);}
        add('g',f.elements.g.value);add('rev',f.elements.rev.value);add('auth',f.elements.auth.value);
        if (action) {
            ptpos(f);add('sx',f.sx.value);add('sy',f.sy.value);
            add('op',action.op);add('node',action.node || 0);add('seq',++sequence);
            if (action.op===1) {
                for (k in before) {
                    if (k.charAt(0)==='k') {if (before[k]) add(k,'1');}
                    else add(k,before[k]);
                }
                if (f.e.value) add('e',f.e.value);
                if (action.click) {add(action.click.name+'.x',action.click.x);add(action.click.name+'.y',action.click.y);}
            } else if (action.op===2) add('n'+action.node,before['n'+action.node]);
        }
        busy=true;
        function receive(status,text) {
            busy=false;
            if (status===200 && (action || !ptediting(f))) {
                var now=values(), patch=ptpacket(text);
                if (patch && patch.url && /^http:\/\//i.test(patch.url)) { window.location.assign(patch.url); return; }
                var keep={};
                if (action) for (k in now) {
                    if (now[k]!==before[k] || (action.op===2 && k!=='n'+action.node && f.elements[k] &&
                        f.elements[k].value!==f.elements[k].defaultValue)) keep[k]=now[k];
                }
                active=document.activeElement;selection=null;
                if (active && /^(text|textarea|search)$/.test(active.type)) {
                    try {selection=[active.name,active.selectionStart,active.selectionEnd];} catch(ignored) {}
                }
                if (ptapply(f,patch,!!action,keep) && action) {
                    for (k in keep) {
                        e=f.elements[k];
                        if (e) {if (/^k/.test(k)) e.checked=keep[k];else e.value=keep[k];}
                    }
                    /* Keep a continuing edit focused and preserve the current caret. */
                    if (selection && action.op===2 && (e=f.elements[selection[0]])) {
                        e.focus();try {e.setSelectionRange(selection[1],selection[2]);} catch(ignored) {}
                    }
                }
            } else if (status!==200 && status!==204) {stopped=true; f.ptaction=null; return;}
            f.e.value='';
            if (queued) {var next=queued;queued=null;send(next);} else later();
        }
        var body=parts.join('&');
        if (window.XMLHttpRequest) {
            var x=new XMLHttpRequest();
            x.open('POST',path,true);
            x.setRequestHeader('Content-Type','application/x-www-form-urlencoded');
            x.onreadystatechange=function () { if (x.readyState===4) receive(x.status,x.responseText); };
            x.send(body);
        } else ptframe(path,body,receive);
    }
    function poll() {send(null);}
    f.ptaction=function () {clearTimeout(editTimer);send({op:1,click:click});click=null;};
    f.onsubmit=function () {if (!f.ptaction) {ptpos(f);return true;} f.ptaction();return false;};
    if (f.addEventListener) {
        f.addEventListener('click',function(ev) {
            var el=ev.target;clearTimeout(hover);click=null;
            if (el && el.type==='image' && /^c[0-9]+$/.test(el.name)) {
                var b=el.getBoundingClientRect();
                click={name:el.name,x:Math.max(0,Math.round(ev.clientX-b.left)),y:Math.max(0,Math.round(ev.clientY-b.top))};
            }
        },true);
        f.addEventListener('input',function(ev) {
            var el=ev.target;
            if (!el || !/^n[0-9]+$/.test(el.name) || !/^(text|textarea|search|email|url|tel)$/.test(el.type)) return;
            clearTimeout(editTimer);editTimer=window.setTimeout(function(){send({op:2,node:+el.name.slice(1)});},250);
        },true);
        var hover=0, last=null, scroll=0;
        f.addEventListener('mouseover',function(ev) {
            var el=ev.target;clearTimeout(hover);
            if (el===last || !el || !/^c[0-9]+$/.test(el.name || '')) return;
            last=el;hover=window.setTimeout(function(){send({op:3,node:+el.name.slice(1)});},250);
        },true);
        window.addEventListener('scroll',function(){
            clearTimeout(scroll);scroll=window.setTimeout(function(){send({op:4});},300);
        },false);
    }
    later();
}
