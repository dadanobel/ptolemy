/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Antikythera, the Mac's half: runs inside the page the Mac's own WebKit has loaded and laid out, and writes that page
 * again for a browser of 2005-2010 (Safari 2-5, Internet Explorer 5 for Mac): plain HTML 4 and CSS 2, every box and
 * every line of text at the place the Mac's layout gave it. The old browser lays nothing out and runs none of the
 * site's scripts; text stays text, links stay links, form controls stay controls. What the user does there comes back
 * as a form post and is replayed here (act), and the page is written again.
 *
 * snapshot(options) -> {html, title, url, width, height, nodes}; act(post) applies a post; settled() resolves when the
 * page has stopped changing. options: sid (session), gen (snapshot number), profile (0 legacy, 1 Safari 4, 2 Safari 5). */
(function () {
    'use strict';
    var PT = window.__antikythera || (window.__antikythera = { next: 1, ids: new WeakMap(), nodes: new Map() });
    function idOf(el) {
        var n = PT.ids.get(el);
        if (!n) {
            n = PT.next++;
            PT.ids.set(el, n);
            PT.nodes.set(n, new WeakRef(el));
        }
        return n;
    }
    function nodeOf(n) {
        var r = PT.nodes.get(+n), el = r && r.deref();
        return el && el.isConnected ? el : null;
    }
    function esc(s) {
        return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
    }
    function resource(s) {
        if (!s) return '';
        if (/^data:image\/(?:png|jpeg|gif|webp);base64,[A-Za-z0-9+/=]+$/i.test(s)) return s;
        try {
            var u = new URL(s, document.baseURI);
            if (!/^https?:$/.test(u.protocol) || u.username || u.password || u.pathname.indexOf('/_pt/') === 0) return '';
            /* as the old browser asks for it: http:// to the gateway, which fetches it over TLS (an old browser's own TLS
             * reaches no site of today: pictures and links of https pages went nowhere) */
            if (u.protocol === 'https:') { u.protocol = 'http:'; if (u.port === '443') u.port = ''; }
            return u.href.replace(/[<>"'()\\]/g, function (c) {return '%' + c.charCodeAt(0).toString(16);});
        } catch (e) { return ''; }
    }
    function px(v) {
        return Math.round(v) + 'px';
    }
    /* rgb()/rgba()/color(srgb ...) as the old browsers take them; null when fully transparent */
    function color(c, profile) {
        var m = /^rgba?\(\s*([\d.]+)[ ,]+([\d.]+)[ ,]+([\d.]+)(?:\s*[,/]\s*([\d.]+%?))?\s*\)$/.exec(c);
        if (!m) {
            m = /^color\(srgb\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)(?:\s*\/\s*([\d.]+%?))?\)$/.exec(c);
            if (!m)
                return null;
            m = [0, m[1] * 255, m[2] * 255, m[3] * 255, m[4]];
        }
        var a = m[4] === undefined ? 1 : /%$/.test(m[4]) ? parseFloat(m[4]) / 100 : +m[4];
        if (a <= 0.004)
            return null;
        var r = Math.round(m[1]), g = Math.round(m[2]), b = Math.round(m[3]);
        if (a < 0.996 && profile > 0)
            return 'rgba(' + r + ',' + g + ',' + b + ',' + Math.round(a * 100) / 100 + ')';
        /* no alpha in the old browser (or none needed): the colour over white, as most pages have it */
        if (a < 0.996) {
            r = Math.round(r * a + 255 * (1 - a));
            g = Math.round(g * a + 255 * (1 - a));
            b = Math.round(b * a + 255 * (1 - a));
        }
        return '#' + ((1 << 24) | (r << 16) | (g << 8) | b).toString(16).slice(1);
    }
    /* The font families a Mac of the time has; anything else is laid out here with the site's font and shown there
     * with the nearest of these, each line then fitted to the width it has here (the client's fit()). */
    var HAVE = {};
    ('helvetica,helvetica neue,arial,verdana,georgia,times,times new roman,courier,courier new,monaco,lucida grande,' +
     'geneva,trebuchet ms,impact,comic sans ms,arial black,andale mono,palatino,optima,futura,gill sans,baskerville,' +
     'didot,hoefler text,charcoal,chicago,new york,symbol,zapf dingbats').split(',').forEach(function (f) { HAVE[f] = 1; });
    var GENERIC = { serif: 'Times', 'sans-serif': 'Helvetica', monospace: 'Monaco', cursive: 'Apple Chancery', fantasy: 'Impact',
                    'system-ui': 'Lucida Grande', '-apple-system': 'Lucida Grande', blinkmacsystemfont: 'Lucida Grande',
                    'ui-sans-serif': 'Lucida Grande', 'ui-serif': 'Times', 'ui-monospace': 'Monaco', 'ui-rounded': 'Helvetica' };
    /* Only embedded faces the source document has loaded. Reading the CSSOM needs no
     * new request, cookies, or host font lookup. Unsupported faces keep their fallback. */
    var initialFonts = new Map();
    function fontBook(profile, initial) {
        if (initial) initialFonts.clear();
        var faces = new Map(), counts = new Map(), used = [];
        function name(s) { return s.trim().replace(/^["']|["']$/g, '').toLowerCase(); }
        function key(f, w, style) {
            return name(f) + '/' + (w === 'normal' ? '400' : w === 'bold' ? '700' : w) + '/' + style;
        }
        if (profile > 0 && document.fonts && document.fonts.size <= 4096 && document.styleSheets.length <= 4096) {
            document.fonts.forEach(function (f) {
                var k = key(f.family, f.weight, f.style);
                counts.set(k, f.status === 'loaded' && !counts.has(k) ? 1 : 2);
            });
            var budget = 4096, sourceBudget = 2800000;
            for (var sheet of document.styleSheets) {
                if (sheet.disabled || (sheet.media.length && !matchMedia(sheet.media.mediaText).matches)) continue;
                var rules;
                try { rules = sheet.cssRules; } catch (_) { continue; }
                for (var r of rules) {
                    if (--budget < 0) break;
                    if (r.type !== CSSRule.FONT_FACE_RULE) continue;
                    var s = r.style, k = key(s.fontFamily, s.fontWeight || 'normal', s.fontStyle || 'normal');
                    if (counts.get(k) !== 1 || s.fontStretch && s.fontStretch !== 'normal') continue;
                    var src = s.getPropertyValue('src');
                    if (src.length > 700000 || src.length > sourceBudget || faces.size >= 16) continue;
                    var m = /^url\(\s*["']?data:(?:font\/(?:woff2?|ttf)|application\/(?:font-woff|octet-stream));base64,([a-zA-Z0-9+/=]+)["']?\s*\)(?:\s+format\(\s*["']?(?:woff2?|truetype)["']?\s*\))?$/i.exec(src);
                    if (m) {
                        var f = initial ? {src:m[1], chars:new Set()} : initialFonts.get(k);
                        if (f && (initial || f.src === m[1])) { faces.set(k, f); sourceBudget -= src.length; }
                    }
                }
                if (budget < 0) break;
            }
        }
        return {
            alias: function (cs, text) {
                var k = key(cs.fontFamily.split(',')[0], cs.fontWeight, cs.fontStyle), f = faces.get(k);
                if (!f || !text || f.chars.size > 256) return '';
                if (!initial) {
                    for (var c of text) if (!f.chars.has(c)) return '';
                    return 'PTWebFace' + f.id + ',';
                }
                if (!f.id) {
                    if (used.length >= 4) return '';
                    used.push(f); f.id = used.length; f.key = k;
                    f.bold = parseInt(cs.fontWeight, 10) >= 600;
                    f.italic = cs.fontStyle === 'italic' || cs.fontStyle === 'oblique';
                }
                for (var ch of text) {
                    f.chars.add(ch);
                    if (f.chars.size > 256) return '';
                }
                return 'PTWebFace' + f.id + ',';
            },
            records: function () {
                var valid = used.filter(f => f.chars.size <= 256);
                for (var f of valid) initialFonts.set(f.key, f);
                return valid.map(f => ({
                    id:f.id, bold:f.bold, italic:f.italic, source:f.src, chars:Array.from(f.chars).sort().join('')
                }));
            }
        };
    }
    function family(list) {
        var names = list.split(',').map(function (s) { return s.trim().replace(/^["']|["']$/g, ''); });
        var mono = /mono|courier|consol|menlo|code/i.test(list), serif = !mono && /serif/i.test(list.replace(/sans-serif/gi, ''));
        var generic = mono ? 'monospace' : serif ? 'serif' : 'sans-serif', pick = mono ? 'Monaco' : serif ? 'Times' : 'Helvetica';
        for (var i = 0; i < names.length; i++) {
            var k = names[i].toLowerCase();
            if (Object.prototype.hasOwnProperty.call(HAVE,k) || Object.prototype.hasOwnProperty.call(GENERIC,k)) {
                pick = HAVE[k] ? names[i] : GENERIC[k];
                break;
            }
        }
        return (/\s/.test(pick) ? '"' + pick + '"' : pick) + ',' + generic;
    }
    function textStyle(cs, deco, height, profile, alias) {
        var s = 'font:' + (cs.fontStyle === 'italic' || cs.fontStyle === 'oblique' ? 'italic ' : '') +
                (parseInt(cs.fontWeight, 10) >= 600 ? 'bold ' : '') + Math.round(parseFloat(cs.fontSize)) + 'px/' + px(height) + ' ' +
                (alias || '') + family(cs.fontFamily) + ';color:' + (color(cs.color, profile) || '#000');
        if (deco)
            s += ';text-decoration:' + deco;
        if (cs.letterSpacing !== 'normal' && parseFloat(cs.letterSpacing))
            s += ';letter-spacing:' + cs.letterSpacing;
        if (cs.fontVariantCaps === 'small-caps')
            s += ';font-variant:small-caps';
        if (profile > 0 && cs.textShadow !== 'none' && cs.textShadow.split(',').length === 1) {
            var t = /^(rgba?\([^)]*\))\s+(-?[\d.]+px)\s+(-?[\d.]+px)\s+([\d.]+px)$/.exec(cs.textShadow), c = t && color(t[1], profile);
            if (c)
                s += ';text-shadow:' + t[2] + ' ' + t[3] + ' ' + t[4] + ' ' + c;
        }
        return s;
    }
    function transformed(text, cs) {
        var t = cs.textTransform;
        return t === 'uppercase' ? text.toUpperCase() : t === 'lowercase' ? text.toLowerCase() :
               t === 'capitalize' ? text.replace(/(^|[\s\-(\["'])([a-zà-ÿа-я])/g, function (m, a, b) { return a + b.toUpperCase(); }) : text;
    }
    /* A text node as the lines the Mac's layout broke it into: [{a, b, left, top, right, bottom}] in viewport pixels */
    function lines(node, range, pre) {
        var text = node.nodeValue, out = [], cur = null, a0 = pre ? 0 : text.search(/\S/), b0 = pre ? text.length : text.replace(/\s+$/, '').length;
        if (a0 < 0 || b0 <= a0)
            return out;
        range.setStart(node, a0); /* without the spaces at its ends: whether those show is the neighbours' business */
        range.setEnd(node, b0);
        var all = range.getClientRects();
        if (!all.length)
            return out;
        if (all.length === 1)
            return all[0].width > 0 ? [{ a: a0, b: b0, left: all[0].left, top: all[0].top, right: all[0].right, bottom: all[0].bottom }] : out;
        function piece(a, b) {
            range.setStart(node, a);
            range.setEnd(node, b);
            var rs = range.getClientRects(), q = null;
            for (var i = 0; i < rs.length; i++)
                if (rs[i].width > 0) {
                    if (q && Math.abs(rs[i].top - q.top) > 2 && b - a > 1) { /* the piece itself wraps: by characters */
                        for (var c = a; c < b; c++)
                            piece(c, c + 1);
                        return;
                    }
                    q = q ? { left: Math.min(q.left, rs[i].left), top: q.top, right: Math.max(q.right, rs[i].right), bottom: q.bottom } : rs[i];
                }
            if (!q)
                return;
            if (!pre && cur && Math.abs(q.top - cur.top) < 3 && q.left >= cur.right - 2 && q.left - cur.right < 40) {
                cur.b = b;
                cur.right = q.right;
                cur.top = Math.min(cur.top, q.top);
                cur.bottom = Math.max(cur.bottom, q.bottom);
            } else
                out.push(cur = { a: a, b: b, left: q.left, top: q.top, right: q.right, bottom: q.bottom });
        }
        var re = pre ? /[^\r\n]+/g : /\S+/g, m;
        while ((m = re.exec(text)))
            piece(m.index, m.index + m[0].length);
        return out;
    }
    function clickKind(el, cs, parentPointer) {
        var t = el.tagName, href = t === 'A' && el.getAttribute('href');
        if (href && /^https?:/i.test(el.href) && href.charAt(0) !== '#')
            return 'link';
        if (href || t === 'BUTTON' || t === 'SUMMARY' || t === 'LABEL' || (t === 'INPUT' && /^(submit|button|image|reset|file|color|range|date|time|datetime-local|month|week)$/.test(el.type)))
            return 'click';
        var role = el.getAttribute('role');
        if ((role && /^(button|link|tab|menuitem|menuitemcheckbox|menuitemradio|option|switch|checkbox|radio|treeitem)$/.test(role)) || el.hasAttribute('onclick'))
            return 'click';
        return cs.cursor === 'pointer' && !parentPointer ? 'click' : null;
    }
    var TEXT_INPUT = /^(text|search|email|url|tel|number|password|)$/;
    function linear(g, profile) { /* linear-gradient(...) along an axis as Safari 4's -webkit-gradient; null otherwise */
        var m = /^linear-gradient\((?:(to [a-z ]+|-?[\d.]+deg),\s*)?(.*)\)$/.exec(g);
        if (!m || profile < 1)
            return null;
        /* Safari 4 draws from one edge or corner to the opposite one: the angle goes to the nearest eighth of a turn */
        var eighth = ['left bottom, left top', 'left bottom, right top', 'left top, right top', 'left top, right bottom', 'left top, left bottom', 'right top, left bottom',
                      'right top, left top', 'right bottom, left top'];
        var named = { 'to top': 0, 'to top right': 1, 'to right top': 1, 'to right': 2, 'to bottom right': 3, 'to right bottom': 3, 'to bottom': 4, 'to bottom left': 5, 'to left bottom': 5,
                      'to left': 6, 'to top left': 7, 'to left top': 7 };
        var dir = !m[1] ? 4 : /deg$/.test(m[1]) ? ((Math.round(parseFloat(m[1]) / 45) % 8) + 8) % 8 : named[m[1]];
        if (dir === undefined)
            return null;
        var stops = m[2].match(/rgba?\([^)]*\)(?:\s+[\d.]+%)?/g), s = '';
        if (!stops || stops.length < 2)
            return null;
        for (var i = 0; i < stops.length; i++) {
            var p = /^(rgba?\([^)]*\))(?:\s+([\d.]+)%)?$/.exec(stops[i]), at = p[2] !== undefined ? p[2] / 100 : i / (stops.length - 1);
            s += ', color-stop(' + Math.round(at * 1000) / 1000 + ', ' + (color(p[1], profile) || 'rgba(0,0,0,0)') + ')';
        }
        return '-webkit-gradient(linear, ' + eighth[dir] + s + ')';
    }

    /* ::before and ::after have no place the DOM can be asked for. For the time of one snapshot each one that shows
     * something stands in the page as a real element with the same computed style, and its original is switched off;
     * the returned function puts the page back. */
    function pseudo(scope) {
        var made = [], marked = [], sheet = document.createElement('style'), all = scope.getElementsByTagName('*'), todo = [];
        for (var i = 0; i < all.length; i++)
            for (var k = 0; k < 2; k++) {
                var ps = getComputedStyle(all[i], k ? '::after' : '::before'), c = ps.content;
                if (!c || c === 'none' || c === 'normal' || ps.display === 'none')
                    continue;
                var text = /^"((?:[^"\\]|\\.)*)"$/.exec(c), paints = ps.backgroundImage !== 'none' || color(ps.backgroundColor, 2) || parseFloat(ps.borderTopWidth) + parseFloat(ps.borderLeftWidth) > 0;
                if (!(text && text[1]) && !paints)
                    continue; /* an empty one that paints nothing: a clearfix */
                var copy = [];
                for (var j = 0; j < ps.length; j++)
                    copy.push([ps[j], ps.getPropertyValue(ps[j])]);
                todo.push([all[i], k, text ? text[1].replace(/\\([0-9a-fA-F]{1,6}) ?/g, function (m, h) { return String.fromCodePoint(parseInt(h, 16)); }).replace(/\\(.)/g, '$1') : '', copy,
                           /^(auto|)$/.test(ps.width) || ps.display === 'inline']);
            }
        sheet.textContent = '[data-pt-b]::before,[data-pt-a]::after{content:none!important;display:none!important}';
        document.head.appendChild(sheet);
        todo.forEach(function (t) {
            var span = document.createElement('span');
            t[3].forEach(function (d) {
                if (!(t[4] && /^(width|height|inline-size|block-size)$/.test(d[0])))
                    span.style.setProperty(d[0], d[1]);
            });
            span.textContent = t[2];
            t[0].setAttribute(t[1] ? 'data-pt-a' : 'data-pt-b', '');
            marked.push([t[0], t[1] ? 'data-pt-a' : 'data-pt-b']);
            t[1] ? t[0].appendChild(span) : t[0].insertBefore(span, t[0].firstChild);
            made.push(span);
        });
        return function () {
            made.forEach(function (n) { n.remove(); });
            marked.forEach(function (m) { m[0].removeAttribute(m[1]); });
            sheet.remove();
        };
    }

    var capturedMovies = new Map();
    var initialPictures = new Map(), livePictures = new Map();
    function pictureURL(sid, gen, id) {
        return livePictures.get(id) || '/_pt/r/' + sid + '/' + gen + '/' + id + '.png';
    }
    function snapshot(o, captureMovies) {
        o = o || {};
        var profile = o.profile | 0, sid = o.sid || '0', gen = o.gen | 0;
        var doc = document, root = doc.documentElement, body = doc.body || root, se = doc.scrollingElement || root;
        var pageW = Math.max(se.scrollWidth, root.clientWidth), pageH = Math.max(se.scrollHeight, root.clientHeight);
        var sx = window.scrollX, sy = window.scrollY, vh = window.innerHeight;
        var fonts = fontBook(profile, captureMovies), classes = new Map(), range = doc.createRange(), count = 0;
        var allowed = Object.create(null), movies = [];
        if (captureMovies) capturedMovies.clear();
        function cls(style) {
            var c = classes.get(style);
            if (!c)
                classes.set(style, c = 'c' + (classes.size + 1));
            return c;
        }
        /* IE's decoration is an ordinary image, behind the real text and links.
         * Flat boxes, one solid/uniformly rounded surface, a single outer shadow
         * and simple axial two-colour gradients. Bound the bitmap work per page. */
        var decor = [], decorPixels = 0;
        function legacyPaint(el, cs, r, ctx, out) {
            if (profile !== -1 || decor.length >= 24 || r.width < 1 || r.height < 1 ||
                ['Top','Right','Bottom','Left'].some(k => parseFloat(cs['border' + k + 'Width']) > 0))
                return false;
            var radii = [cs.borderTopLeftRadius, cs.borderTopRightRadius, cs.borderBottomRightRadius, cs.borderBottomLeftRadius];
            if (!radii.every(v => v === radii[0]) || !/^\d+(\.\d+)?px$/.test(radii[0]))
                return false;
            var radius = Math.min(parseFloat(radii[0]), r.width/2, r.height/2);
            var shadow = cs.boxShadow.match(/^(rgba?\([\d.,\s]+\)) (-?[\d.]+)px (-?[\d.]+)px ([\d.]+)px 0px$/);
            var grad = cs.backgroundImage.match(/^linear-gradient\((?:(to bottom|to right|180deg|90deg), )?(rgba?\([\d.,\s]+\)), (rgba?\([\d.,\s]+\))\)$/);
            if ((!radius && !shadow && !grad) || (cs.boxShadow !== 'none' && !shadow) || (cs.backgroundImage !== 'none' && !grad))
                return false;
            var fill = color(cs.backgroundColor, 2);
            if (!fill && !grad) return false;
            var horizontal = grad && (grad[1] === '90deg' || grad[1] === 'to right');
            var pad = shadow ? Math.ceil(Math.max(Math.abs(+shadow[2]), Math.abs(+shadow[3])) + 2 * +shadow[4]) : 0;
            var w = Math.ceil(r.width), h = Math.ceil(r.height);
            var strip = grad && !radius && !shadow;
            var cw = strip && !horizontal ? 1 : w + 2*pad, ch = strip && horizontal ? 1 : h + 2*pad;
            if (cw > 2048 || ch > 2048 || decorPixels + cw*ch > 512*1024) return false;
            var canvas = document.createElement('canvas');
            canvas.width = cw; canvas.height = ch;
            var g = canvas.getContext('2d');
            if (!g) return false;
            if (grad) {
                var brush = horizontal ? g.createLinearGradient(pad,pad,pad+w,pad) : g.createLinearGradient(pad,pad,pad,pad+h);
                brush.addColorStop(0,grad[2]); brush.addColorStop(1,grad[3]); g.fillStyle = brush;
            } else g.fillStyle = fill;
            if (shadow) {
                g.shadowColor=shadow[1]; g.shadowOffsetX=+shadow[2]; g.shadowOffsetY=+shadow[3]; g.shadowBlur=+shadow[4];
            }
            g.beginPath(); g.roundRect(pad,pad,strip?cw:w,strip?ch:h,radius); g.fill();
            var id=idOf(el), png=canvas.toDataURL('image/png');
            decor.push({id:id,png:png}); decorPixels+=cw*ch;
            var bounds={left:r.left-pad,top:r.top-pad};
            out.push('<img src="' + pictureURL(sid, gen, id) + '" alt="" style="' +
                box(bounds,ctx,size(w+2*pad,h+2*pad)) + '">');
            return true;
        }
        function decoration(el, cs, r) { /* the box's own paint: background, borders, corners, shadow; '' when none */
            var s = '', bg = color(cs.backgroundColor, profile), w = r.width, h = r.height, sides = ['Top', 'Right', 'Bottom', 'Left'], bw = [0, 0, 0, 0];
            if (bg)
                s += ';background-color:' + bg;
            var bi = cs.backgroundImage;
            if (bi && bi !== 'none') {
                var url = /^url\("?([^")]+)"?\)$/.exec(bi), grad = !url && linear(bi, profile);
                if (url && resource(url[1]))
                    s += ';background-image:url(' + JSON.stringify(resource(url[1])) + ');background-repeat:' + cs.backgroundRepeat.split(',')[0] + ';background-position:' +
                         cs.backgroundPosition.split(',')[0] + (cs.backgroundSize !== 'auto' && profile > 0 ? ';-webkit-background-size:' + cs.backgroundSize.split(',')[0] : '');
                else if (grad)
                    s += ';background-image:' + grad;
                else if (!bg && !url) { /* a gradient the old browser cannot draw: its first colour */
                    var first = /rgba?\([^)]*\)/.exec(bi), c = first && color(first[0], profile);
                    if (c)
                        s += ';background-color:' + c;
                }
            }
            for (var i = 0; i < 4; i++) {
                var bs = cs['border' + sides[i] + 'Style'], c2 = color(cs['border' + sides[i] + 'Color'], profile), n = parseFloat(cs['border' + sides[i] + 'Width']);
                if (bs !== 'none' && bs !== 'hidden' && c2 && n >= 0.5) {
                    bw[i] = Math.max(1, Math.round(n));
                    s += ';border-' + sides[i].toLowerCase() + ':' + bw[i] + 'px ' + (/^(solid|dashed|dotted|double)$/.test(bs) ? bs : 'solid') + ' ' + c2;
                }
            }
            if (profile > 0) {
                var rad = [cs.borderTopLeftRadius, cs.borderTopRightRadius, cs.borderBottomRightRadius, cs.borderBottomLeftRadius].map(function (v) {
                    var q = parseFloat(v);
                    return /%/.test(v) ? Math.round(Math.min(w, h) * q / 100) : Math.round(Math.min(q, Math.min(w, h) / 2));
                }), corner = ['top-left', 'top-right', 'bottom-right', 'bottom-left'];
                if (s)
                    for (var k = 0; k < 4; k++)
                        if (rad[k])
                            s += ';-webkit-border-' + corner[k] + '-radius:' + rad[k] + 'px';
                var sh = cs.boxShadow;
                if (sh !== 'none' && sh.indexOf('inset') < 0 && sh.split(/,(?![^(]*\))/).length === 1) {
                    var t = /^(rgba?\([^)]*\))\s+(-?[\d.]+px)\s+(-?[\d.]+px)\s+([\d.]+px)/.exec(sh), c3 = t && color(t[1], profile);
                    if (c3)
                        s += ';-webkit-box-shadow:' + t[2] + ' ' + t[3] + ' ' + t[4] + ' ' + c3;
                }
            }
            return s ? { style: s.slice(1), w: w - bw[1] - bw[3], h: h - bw[0] - bw[2] } : null;
        }
        function box(r, ctx, extra) {
            return 'left:' + px(r.left - ctx.x) + ';top:' + px(r.top - ctx.y) + (extra || '');
        }
        function size(w, h) {
            return ';width:' + px(Math.max(0, w)) + ';height:' + px(Math.max(0, h));
        }
        function overlay(el, kind, r, ctx, out) {
            if (r.width < 2 || r.height < 2)
                return;
            var w = Math.round(r.width), h = Math.round(r.height), label = esc((el.getAttribute('aria-label') || el.title || '').slice(0, 80));
            if (kind === 'link' && !resource(el.href)) return;
            if (kind !== 'link' && !el.disabled && !(el.tagName==='INPUT' && el.type==='file')) allowed[idOf(el)]='click';
            if (kind === 'link')
                out.push('<a href="' + esc(resource(el.href)) + '"' + (label ? ' title="' + label + '"' : '') + ' style="' + box(r, ctx) + '"><img src="/_pt/t.gif" width="' + w +
                         '" height="' + h + '" alt=""></a>');
            else
                out.push('<input type="image" src="/_pt/t.gif" name="c' + idOf(el) + '" alt=""' + (label ? ' title="' + label + '"' : '') + ' style="' + box(r, ctx, size(w, h)) + '">');
        }
        var nativeFields = new Map();
        function systemField(el, cs) {
            if ((el.tagName !== 'TEXTAREA' && !(el.tagName === 'INPUT' && TEXT_INPUT.test(el.type))) ||
                cs.appearance !== 'auto' || cs.backgroundImage !== 'none') return false;
            var key = el.tagName + '/' + el.type + '/' + cs.colorScheme, shape = nativeFields.get(key);
            if (!shape) {
                /* A shadow tree keeps the page's selectors off the native sample. */
                var holder = doc.createElement('div'), probe = doc.createElement(el.tagName);
                holder.style.setProperty('display', 'none', 'important');
                probe.style.colorScheme = cs.colorScheme;
                if (el.tagName === 'INPUT') probe.type = el.type;
                holder.attachShadow({mode:'closed'}).appendChild(probe);
                doc.documentElement.appendChild(holder);
                var ua = getComputedStyle(probe);
                shape = [ua.border, ua.backgroundColor];
                holder.remove();
                nativeFields.set(key, shape);
            }
            return !!cs.border && cs.border === shape[0] && cs.backgroundColor === shape[1];
        }
        function control(el, cs, r, ctx, out) { /* a form control the old browser draws and edits itself */
            var t = el.tagName, n = idOf(el), bw = parseFloat(cs.borderLeftWidth) || 0, pl = parseFloat(cs.paddingLeft) || 0, pr = parseFloat(cs.paddingRight) || 0, bc = color(cs.borderLeftColor, profile);
            var pt = parseFloat(cs.paddingTop) || 0, pb = parseFloat(cs.paddingBottom) || 0;
            var bg = color(cs.backgroundColor, profile) || 'transparent', dir = cs.direction === 'rtl' ? ' dir="rtl"' : '';
            /* An explicit border or background can suppress the system bezel even with identical CSS values. */
            var st = box(r, ctx, size(r.width - 2 * bw - pl - pr, r.height - 2 * bw - pt - pb)) +
                     ';font:' + Math.round(parseFloat(cs.fontSize)) + 'px ' + family(cs.fontFamily) + ';color:' + (color(cs.color, profile) || '#000');
            if (!systemField(el, cs))
                st += ';background:' + bg + ';border:' + (bw >= 0.5 && bc && cs.borderLeftStyle !== 'none' ?
                      Math.max(1, Math.round(bw)) + 'px ' + cs.borderLeftStyle + ' ' + bc : '0');
            st += ';padding:' + px(pt) + ' ' + px(pr) + ' ' + px(pb) + ' ' + px(pl);
            if (!el.disabled) allowed[n] = /^(radio|checkbox)$/.test(el.type) ? 'check' : 'field';
            if (t === 'SELECT') {
                var s = '<select name="n' + n + '"' + dir + ' onchange="pt(' + n + ')" style="' + box(r, ctx, ';width:' + px(r.width)) + '"' + (el.multiple ? ' multiple' : '') + (el.disabled ? ' disabled' : '') + '>';
                for (var i = 0; i < el.options.length && i < 500; i++)
                    s += '<option value="' + i + '"' + (el.options[i].selected ? ' selected' : '') + '>' + esc(el.options[i].text) + '</option>';
                out.push(s + '</select>');
            } else if (t === 'TEXTAREA')
                out.push('<textarea name="n' + n + '"' + dir + ' style="' + esc(st) + '"' + (el.disabled ? ' disabled' : '') + '>' + esc(el.value) + '</textarea>');
            else if (el.type === 'checkbox' || el.type === 'radio')
                out.push('<input type="' + el.type + '" name="k' + n + '"' + dir + ' value="1" onclick="pt(' + n + ')"' + (el.checked ? ' checked' : '') + (el.disabled ? ' disabled' : '') + ' style="' + box(r, ctx) + '">');
            else
                out.push('<input type="' + (el.type === 'password' ? 'password' : 'text') + '" name="n' + n + '"' + dir + ' value="' + esc(el.value) + '"' +
                         (el.placeholder && profile > 0 ? ' placeholder="' + esc(el.placeholder) + '"' : '') + (el.disabled ? ' disabled' : '') + ' style="' + esc(st) + '">');
        }
        function image(el, r, ctx, out, src) {
            src=resource(src);
            if (!src || r.width < 1 || r.height < 1)
                return;
            var fit = getComputedStyle(el).objectFit, nw = el.naturalWidth, nh = el.naturalHeight, w = r.width, h = r.height;
            if ((fit === 'cover' || fit === 'contain') && nw && nh && Math.abs(nw / nh - w / h) > 0.02) {
                var k = fit === 'cover' ? Math.max(w / nw, h / nh) : Math.min(w / nw, h / nh), iw = nw * k, ih = nh * k;
                out.push('<div style="' + box(r, ctx, size(w, h)) + ';overflow:hidden"><img src="' + esc(src) + '" alt="" style="left:' + px((w - iw) / 2) + ';top:' + px((h - ih) / 2) +
                         size(iw, ih) + '"></div>');
            } else
                out.push('<img src="' + esc(src) + '" alt="' + esc((el.alt || '').slice(0, 120)) + '" style="' + box(r, ctx, size(w, h)) + '">');
        }
        function raster(el) { /* a canvas as PNG; an inline SVG is drawn by the caller's pass (rasters) */
            try {
                return el.toDataURL('image/png');
            } catch (e) {
                return null;
            }
        }
        var svgs = [];
        function decoOf(el, cs, inherited) { /* underline and line-through reach the text from the ancestor that sets them */
            var d = cs.textDecorationLine;
            return d && d !== 'none' ? d.replace('overline', '').trim() || inherited : inherited;
        }
        /* Children in the order of the document, each with the layer it is painted on: 0 the flow, 1 positioned (z-index
         * auto or 0), z + 1 above that, z itself when negative. .layered: some child is painted out of its turn. The page
         * is written in the document's order - what the old browser reads, finds and copies - and a child on another
         * layer is wrapped in a box with that z-index (walk). */
        function order(el) {
            /* a web component shows its shadow tree, and a <slot> in it shows what the page put there (or its own content) */
            var kids = [], i = 0, given = el.tagName === 'SLOT' && el.assignedNodes ? el.assignedNodes({ flatten: true }) : [];
            var list = given.length ? given : Array.prototype.slice.call((el.shadowRoot || el).childNodes);
            for (var k = 0; k < list.length; k++) {
                var c = list[k];
                var z = 0;
                if (c.nodeType === 1) {
                    var s = getComputedStyle(c);
                    if (s.position !== 'static')
                        z = s.zIndex === 'auto' || !+s.zIndex ? 1 : +s.zIndex < 0 ? +s.zIndex : +s.zIndex + 1;
                }
                if (kids.length && z < kids[kids.length - 1][0])
                    kids.layered = true;
                kids.push([z, i++, c]);
            }
            return kids;
        }
        function walk(el, ctx, out, deco, parentPointer) {
            var cs = getComputedStyle(el), t = el.tagName;
            if (cs.display === 'none' || +cs.opacity < 0.02 || t === 'SCRIPT' || t === 'STYLE' || t === 'NOSCRIPT' || t === 'TEMPLATE' || t === 'HEAD' || t === 'LINK' || t === 'META')
                return;
            var r = el.getBoundingClientRect(), hidden = cs.visibility !== 'visible', isRoot = el === root || el === body;
            if (!isRoot && (r.right + sx < -50 || r.bottom + sy < -50) && cs.position !== 'static')
                return; /* parked off the page (menus, text for screen readers) */
            count++;
            var mine = out, inner = ctx, clip = !isRoot && (cs.overflowX !== 'visible' || cs.overflowY !== 'visible') && cs.display !== 'inline', fixed = cs.position === 'fixed';
            var faded = +cs.opacity < 0.98 && profile > 0, d = hidden || isRoot ? null : decoration(el, cs, r);
            if (t === 'IMG' || t === 'CANVAS' || t === 'svg' || t === 'VIDEO' || t === 'IFRAME' || t === 'INPUT' || t === 'TEXTAREA' || t === 'SELECT' || t === 'BR' || t === 'HR' || t === 'OBJECT' || t === 'EMBED') {
                if (hidden)
                    return;
                if (d && t !== 'INPUT' && t !== 'TEXTAREA' && t !== 'SELECT')
                    out.push('<div class="' + cls(d.style) + '" style="' + box(r, ctx, size(d.w, d.h)) + '"></div>');
                if (t === 'IMG')
                    image(el, r, ctx, out, el.currentSrc || el.getAttribute('data-src') || el.getAttribute('data-lazy-src') || el.getAttribute('data-original') || el.src);
                else if (t === 'CANVAS')
                    image(el, r, ctx, out, raster(el));
                else if (t === 'svg' && r.width >= 1 && r.height >= 1) {
                    svgs.push(el);
                    out.push('<img src="' + pictureURL(sid, gen, idOf(el)) + '" alt="" style="' + box(r, ctx, size(r.width, r.height)) + '">');
                } else if (t === 'VIDEO') {
                    var sourceTag = el.querySelector('source[src]');
                    var raw = el.currentSrc || el.src || (sourceTag && sourceTag.src) || '';
                    var src = resource(raw), id = idOf(el), playable = /^https?:/.test(src) ? src : '';
                    var prefix = raw.length <= 1398150 && /^data:(?:video\/mp4|video\/mp2t|audio\/mp4);base64,/i.exec(raw);
                    if (prefix && raw.length - prefix[0].length <= 1398104) {
                        if (captureMovies && movies.length < 2) {
                            movies.push({id:id, bytes:raw.slice(prefix[0].length)});
                            capturedMovies.set(id, raw);
                        }
                        if (capturedMovies.get(id) === raw)
                            playable = '/_pt/m/' + sid + '/' + gen + '/' + id;
                    }
                    if (profile > 0 && playable)
                        out.push('<video src="' + esc(playable) + '" controls' + (el.poster ? ' poster="' + esc(resource(el.poster)) + '"' : '') + ' style="' + box(r, ctx, size(r.width, r.height)) + '"></video>');
                    else {
                        if (el.poster)
                            image(el, r, ctx, out, el.poster);
                        if (playable)
                            out.push('<a href="' + esc(playable) + '" style="' + box(r, ctx, size(r.width, r.height)) + '">Play</a>');
                    }
                } else if (t === 'INPUT' && !(TEXT_INPUT.test(el.type) || el.type === 'checkbox' || el.type === 'radio')) {
                    if (el.type !== 'hidden') {
                        if (d)
                            out.push('<div class="' + cls(d.style) + '" style="' + box(r, ctx, size(d.w, d.h)) + '"></div>');
                        if (el.value && /^(submit|button|reset)$/.test(el.type))
                            out.push('<span class="' + cls(textStyle(cs, null, r.height, profile) + ';text-align:center') + '" style="' + box(r, ctx, ';width:' + px(r.width)) + '">' + esc(el.value) + '</span>');
                        overlay(el, 'click', r, ctx, out);
                    }
                } else if (t === 'INPUT' || t === 'TEXTAREA' || t === 'SELECT')
                    control(el, cs, r, ctx, out);
                return;
            }
            if (clip || fixed || faded) { /* a box of its own in the old page: it clips, scrolls, stays put or fades as one */
                mine = [];
                var bl = parseFloat(cs.borderLeftWidth) || 0, bt = parseFloat(cs.borderTopWidth) || 0;
                inner = { x: r.left + bl - el.scrollLeft, y: r.top + bt - el.scrollTop };
            }
            if (d && !(mine === out && legacyPaint(el, cs, r, ctx, out)))
                (mine === out ? out : mine).push(mine === out ? '<div class="' + cls(d.style) + '" style="' + box(r, ctx, size(d.w, d.h)) + '"></div>' : '');
            var pointer = cs.cursor === 'pointer', myDeco = decoOf(el, cs, deco), kind = hidden ? null : clickKind(el, cs, parentPointer);
            if (cs.display === 'list-item' && cs.listStyleType !== 'none' && !hidden && el.parentNode) {
                var lh = parseFloat(cs.lineHeight) || parseFloat(cs.fontSize) * 1.2, mark = '•';
                if (/decimal|alpha|roman/.test(cs.listStyleType)) {
                    var n = (el.parentNode.start || 1) - 1;
                    for (var p = el; p; p = p.previousElementSibling)
                        n += p.tagName === 'LI' ? 1 : 0;
                    mark = (el.value > 0 ? el.value : n) + '.';
                }
                mine.push('<span class="' + cls(textStyle(cs, null, lh, profile) + ';text-align:right') + '" style="' + box({ left: r.left + (parseFloat(cs.paddingLeft) || 0) - 46, top: r.top + (parseFloat(cs.paddingTop) || 0) }, inner, ';width:40px') + '">' + mark + '</span>');
            }
            var kids = order(el);
            for (var i = 0; i < kids.length; i++) {
                var c = kids[i][2];
                if (c.nodeType === 1 && kids.layered && kids[i][0]) {
                    var layer = [];
                    walk(c, inner, layer, myDeco, pointer || parentPointer);
                    if (layer.length)
                        mine.push('<div class="z" style="z-index:' + kids[i][0] + '">' + layer.join('') + '</div>');
                } else if (c.nodeType === 1)
                    walk(c, inner, mine, myDeco, pointer || parentPointer);
                else if (c.nodeType === 3 && !hidden && /\S/.test(c.nodeValue)) {
                    var pre = /^pre/.test(cs.whiteSpace), ls = lines(c, range, pre);
                    for (var j = 0; j < ls.length; j++) {
                        var L = ls[j], text = c.nodeValue.slice(L.a, L.b);
                        text = transformed(pre ? text.replace(/[\r\n]+$/, '') : text.replace(/\s+/g, ' ').replace(/^ | $/g, ''), cs);
                        if (!text || (L.right + sx < 0) || L.bottom - L.top < 1)
                            continue;
                        mine.push('<span class="' + cls(textStyle(cs, myDeco, L.bottom - L.top, profile, fonts.alias(cs, text))) + '" style="' + box(L, inner, pre ? ';white-space:pre' : '') + '" w="' + Math.round(L.right - L.left) + '">' + esc(text) + '</span>');
                    }
                }
            }
            if (kind) { /* over everything of its own, under whatever the page paints later */
                var rs = cs.display === 'inline' ? el.getClientRects() : [r];
                for (var q = 0; q < rs.length && q < 8; q++)
                    overlay(el, kind, rs[q], inner, mine);
            }
            if (mine !== out) {
                var st = fixed ? 'position:fixed;left:' + px(r.left) + (r.bottom >= vh - 2 && r.top > vh / 2 ? ';bottom:' + px(vh - r.bottom) : ';top:' + px(r.top)) : box(r, ctx);
                var scrolls = clip && (/auto|scroll/.test(cs.overflowY) && el.scrollHeight > el.clientHeight + 1 || /auto|scroll/.test(cs.overflowX) && el.scrollWidth > el.clientWidth + 1);
                /* Flattening removes empty layout boxes. Keep the original scroll range, including blank trailing space. */
                if (scrolls)
                    mine.unshift('<div style="left:0;top:0' + size(el.scrollWidth, el.scrollHeight) + '"></div>');
                st += size(d ? d.w : r.width, d ? d.h : r.height) + (clip ? ';overflow:' + (scrolls ? 'auto' : 'hidden') : '') + (faded ? ';opacity:' + Math.round(cs.opacity * 100) / 100 : '');
                out.push('<div' + (d ? ' class="' + cls(d.style) + '"' : '') + ' style="' + esc(st) + '">' + mine.join('') + '</div>');
            }
        }
        var out = [], ctx = { x: -sx, y: -sy }, undo = pseudo(body);
        try {
            walk(root, ctx, out, null, false);
        } finally {
            undo();
        }
        var bg = color(getComputedStyle(body).backgroundColor, 0) || color(getComputedStyle(root).backgroundColor, 0) || '#ffffff', css = '';
        classes.forEach(function (c, style) { css += '.' + c + '{' + style + '}\n'; });
        var html = '<!DOCTYPE HTML PUBLIC "-//W3C//DTD HTML 4.01//EN" "http://www.w3.org/TR/html4/strict.dtd">\n<html><head><meta http-equiv="Content-Type" content="text/html; charset=utf-8">' +
                   '<title>' + esc(doc.title) + '</title>\n<style type="text/css">\nbody{margin:0;padding:0;background:' + bg + '}\nform{margin:0}\n' +
                   '#pt{position:relative;width:' + pageW + 'px;height:' + pageH + 'px;overflow:hidden}\n#pt div,#pt span,#pt a,#pt img,#pt input,#pt textarea,#pt select,#pt video{position:absolute;margin:0;padding:0}\n' +
                   '#pt span{white-space:nowrap}\n#pt div.z{left:0;top:0;width:0;height:0}\n#pt img{border:0}\n#pt a img{display:block;position:static}\n' + css + '</style></head>\n<body><form id="ptf" method="post" action="/_pt/f/' + sid + '">' +
                   '<input type="hidden" name="auth" value="' + esc(o.auth || '') + '"><input type="hidden" name="rev" value="0"><input type="hidden" name="width" value="0"><input type="hidden" name="g" value="' + gen + '"><input type="hidden" name="e" value=""><input type="hidden" name="sx" value="0"><input type="hidden" name="sy" value="0">' +
                   '<div id="pt">' + out.join('\n') + '</div></form>\n<script type="text/javascript" src="/_pt/client.js"></script><script type="text/javascript">ptstart(' + window.innerWidth + ',' + (o.sx | 0) + ',' + (o.sy | 0) + ');</script></body></html>\n';
        PT.record = { parts:out.filter(Boolean), css:html.slice(html.indexOf('<style type="text/css">')+23, html.indexOf('</style>')),
                      title:doc.title, allowed:allowed, hasPictures:!!(svgs.length || decor.length) };
        return { html: html, fonts: fonts.records(), title: doc.title, url: location.href, width: pageW, height: pageH, nodes: count, svg: svgs.map(idOf).concat(decor), movies: movies };
    }

    /* Inline SVG as PNG, drawn by this engine: [{id, png: data URL}] for the ids snapshot() listed. */
    function rasters(ids) {
        var pixels = 0;
        return Promise.all(ids.slice(0, 128).map(function (n) {
            if (typeof n === 'object') return n; /* generated decoration, already serialized */
            var el = nodeOf(n);
            if (!el)
                return null;
            var r = el.getBoundingClientRect(), copy = el.cloneNode(true), cs = getComputedStyle(el), scale = 2;
            var width = Math.ceil(r.width * scale), height = Math.ceil(r.height * scale);
            if (!width || !height || width > 4096 || height > 4096 || pixels + width * height > 4194304) return null;
            pixels += width * height;
            copy.setAttribute('xmlns', 'http://www.w3.org/2000/svg');
            copy.setAttribute('width', r.width);
            copy.setAttribute('height', r.height);
            copy.style.color = cs.color;
            copy.style.fill = cs.fill;
            copy.style.stroke = cs.stroke;
            return new Promise(function (done) {
                var img = new Image();
                img.onload = function () {
                    var c = document.createElement('canvas');
                    c.width = Math.max(1, Math.round(r.width * scale));
                    c.height = Math.max(1, Math.round(r.height * scale));
                    c.getContext('2d').drawImage(img, 0, 0, c.width, c.height);
                    try {
                        done({ id: n, png: c.toDataURL('image/png') });
                    } catch (e) {
                        done(null);
                    }
                };
                img.onerror = function () { done(null); };
                img.src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(new XMLSerializer().serializeToString(copy));
            });
        })).then(function (a) { return a.filter(Boolean); });
    }

    /* What the user did in the old browser, replayed: post = {fields: {id: text}, checks: [id], click: {id, x, y},
     * event: [kind, id]} as the gateway decoded the form (web.c). */
    function setValue(el, v) {
        var proto = el.tagName === 'TEXTAREA' ? HTMLTextAreaElement.prototype : el.tagName === 'SELECT' ? HTMLSelectElement.prototype : HTMLInputElement.prototype;
        Object.getOwnPropertyDescriptor(proto, 'value').set.call(el, v); /* past a framework's own setter */
        el.dispatchEvent(new Event('input', { bubbles: true }));
        el.dispatchEvent(new Event('change', { bubbles: true }));
    }
    function click(el, x, y) {
        el.scrollIntoView({ block: 'nearest', inline: 'nearest' });
        var r = el.getBoundingClientRect(), cx = r.left + Math.min(Math.max(x, 1), Math.max(1, r.width - 1)), cy = r.top + Math.min(Math.max(y, 1), Math.max(1, r.height - 1));
        var at = el.getRootNode().elementFromPoint ? el.getRootNode().elementFromPoint(cx,cy) : document.elementFromPoint(cx,cy);
        if (!at || !(el===at || el.contains(at))) return false;
        var target=at, o = { bubbles: true, cancelable: true, composed: true, view: window, clientX: cx, clientY: cy, button: 0 };
        ['pointerover', 'mouseover', 'pointerdown', 'mousedown'].forEach(function (k) { target.dispatchEvent(new (k.charAt(0) === 'p' ? PointerEvent : MouseEvent)(k, o)); });
        if (target.focus)
            target.focus({ preventScroll: true });
        ['pointerup', 'mouseup'].forEach(function (k) { target.dispatchEvent(new (k.charAt(0) === 'p' ? PointerEvent : MouseEvent)(k, o)); });
        target.dispatchEvent(new MouseEvent('click', o));
        return true;
    }
    function act(post) {
        var record=recordFor(post.rev || 0);
        if (!record) return {stale:true};
        var allowed=record.allowed;
        var last = null, fields = post.fields || {}, checks = {}, done = { fields: 0, checks: 0, click: 0, enter: 0 };
        (post.checks || []).forEach(function (n) { checks[n] = 1; });
        Object.keys(fields).forEach(function (n) {
            var el = nodeOf(n);
            if (allowed[n]!=='field' || !el || el.disabled || !el.getClientRects().length || !(el.tagName==='SELECT' || el.tagName==='TEXTAREA' || (el.tagName==='INPUT' && TEXT_INPUT.test(el.type))))
                return;
            if (el.tagName === 'SELECT') {
                var want = +fields[n];
                if (el.selectedIndex !== want && want >= 0 && want < el.options.length) {
                    el.selectedIndex = want;
                    el.dispatchEvent(new Event('input', { bubbles: true }));
                    el.dispatchEvent(new Event('change', { bubbles: true }));
                    done.fields++;
                }
            } else if (el.value !== fields[n]) {
                setValue(el, fields[n]);
                last = el;
                done.fields++;
            }
        });
        Object.keys(allowed).forEach(function (key) {
            var n=+key, ref=PT.nodes.get(n);
            if (allowed[n]!=='check' || !ref) return;
            var el = ref.deref();
            if (el && el.isConnected && el.tagName === 'INPUT' && (el.type === 'checkbox' || el.type === 'radio') && !el.disabled && el.getClientRects().length && el.checked !== !!checks[n] &&
                (el.type === 'checkbox' || checks[n])) {
                click(el, 2, 2);
                done.checks++;
            }
        });
        if (post.click && allowed[post.click.id]==="click" && nodeOf(post.click.id) && !nodeOf(post.click.id).disabled && nodeOf(post.click.id).getClientRects().length) {
            done.click = click(nodeOf(post.click.id), post.click.x | 0, post.click.y | 0) ? 1 : 0;
        } else if (!post.event && last) { /* Return in a text field: the field's form goes, as it would here */
            var o = { bubbles: true, cancelable: true, key: 'Enter', code: 'Enter', keyCode: 13, which: 13 };
            if (last.dispatchEvent(new KeyboardEvent('keydown', o)) && last.dispatchEvent(new KeyboardEvent('keypress', o)) && last.form && last.tagName !== 'TEXTAREA')
                last.form.requestSubmit ? last.form.requestSubmit() : last.form.submit();
            last.dispatchEvent(new KeyboardEvent('keyup', o));
            done.enter = 1;
        }
        return done;
    }
    /* Resolves once the page has made no change for quiet ms (at most limit ms): scripts, loads and transitions done. */
    function settled(quiet, limit) {
        quiet = quiet || 300;
        limit = limit || 4000;
        return new Promise(function (resolve) {
            var start = Date.now(), timer, mo = new MutationObserver(arm);
            function finish() {
                mo.disconnect();
                resolve(Date.now() - start);
            }
            function arm() {
                clearTimeout(timer);
                timer = setTimeout(finish, Date.now() - start + quiet > limit ? Math.max(0, limit - (Date.now() - start)) : quiet);
            }
            mo.observe(document, { subtree: true, childList: true, attributes: true, characterData: true });
            arm();
        });
    }
    var observer, dirty=true, current, pending, options, sequence=0, force=false;
    function mark() { dirty=true; }
    function recordFor(rev) {
        if (pending && pending.rev===rev) return pending;
        return current && current.rev===rev ? current : null;
    }
    function startWatching() {
        if (!observer) {
            observer=new MutationObserver(mark);
            window.addEventListener('resize',mark);
            document.addEventListener('load',mark,true);
            document.addEventListener('input',mark,true);
        }
        observer.disconnect(); /* ignore temporary pseudo-elements used by our own capture */
        observer.observe(document,{childList:true,characterData:true,attributes:true,subtree:true});
        dirty=false;
    }
    PT.snapshot = function (o) {
        initialPictures.clear(); livePictures.clear();
        options=o; pending=null; sequence=0; force=false;
        var result=snapshot(o,true);
        current=PT.record; current.rev=0; startWatching();
        return result;
    };
    /* Exactly one unacknowledged delta. A lost response or an edit during transit can retry the old revision. */
    PT.poll = function(rev, gen) {
        if (!options || options.gen!==gen) return null;
        if (pending && rev===pending.rev) {current=pending; pending=null;}
        if (!current || current.rev!==rev) return null;
        if (pending) return pending.xml;
        if (!dirty && !observer.takeRecords().length) return '';
        snapshot(options);
        var next=PT.record, a=current.parts, b=next.parts, lo=0, hi=0;
        while (!force && lo<a.length && lo<b.length && a[lo]===b[lo]) lo++;
        while (!force && hi<a.length-lo && hi<b.length-lo && a[a.length-1-hi]===b[b.length-1-hi]) hi++;
        startWatching();
        force=false;
        if (lo===a.length && lo===b.length && current.css===next.css && current.title===next.title) return '';
        next.rev=rev+1;
        next.xml='<update base="'+rev+'" rev="'+next.rev+'" at="'+lo+'" remove="'+(a.length-lo-hi)+'"><html>'+
            esc(b.slice(lo,b.length-hi).join(''))+'</html><title>'+esc(next.title)+'</title>'+
            (current.css!==next.css ? '<css>'+esc(next.css)+'</css>' : '')+'</update>';
        pending=next;
        return next.xml;
    };
    /* Live PNGs travel in the same revision as their markup. Private raster URLs keep serving the initial image. */
    async function pollPictures(rev, gen) {
        if (!options || options.gen !== gen || (pending && rev !== pending.rev)) return PT.poll(rev, gen);
        if (observer.takeRecords().length) dirty = true;
        if (!dirty || (options.profile !== -1 && !document.querySelector('svg') && !current.hasPictures))
            return PT.poll(rev, gen);
        var captured = snapshot(options);
        startWatching();
        var pngs = await rasters(captured.svg);
        if (!options || options.gen !== gen) return null;
        var changedDuringCapture = dirty || observer.takeRecords().length > 0;
        var bytes = 0;
        livePictures.clear();
        for (var pic of pngs) {
            if (pic.png === initialPictures.get(pic.id) || bytes + pic.png.length > 2 * 1024 * 1024) continue;
            livePictures.set(pic.id, pic.png);
            bytes += pic.png.length;
        }
        dirty = true;
        var result = PT.poll(rev, gen);
        if (changedDuringCapture) dirty = true;
        return result;
    }
    PT.update = function(post, poll) {
        poll = poll || PT.poll;
        if (!options || options.gen!==post.g || options.auth!==post.auth) return null;
        var rev=post.rev || 0;
        if (!post.op) return poll(rev,post.g);
        var r=recordFor(rev), n=post.node, el=nodeOf(n);
        if (!r || !post.seq || post.seq>sequence+1 || post.seq<sequence) return null;
        if (post.seq===sequence) return poll(rev,post.g);
        if (pending && pending.rev===rev) {current=pending; pending=null;}
        pending=null; /* the guest still has current; replace its unacknowledged delta after the edit */
        if (post.op===1) {
            act(post);
            force=true; /* a submit handler may clear a field back to its original, rendered value */
        } else if (post.op===2) {
            if (r.allowed[n]!=='field' || !el || el.disabled || !el.getClientRects().length ||
                !(el.tagName==='TEXTAREA' || (el.tagName==='INPUT' && /^(text|search|email|tel|url)$/.test(el.type))) ||
                typeof post.fields[n]!=='string') return null;
            var proto=el.tagName==='TEXTAREA' ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
            Object.getOwnPropertyDescriptor(proto,'value').set.call(el,post.fields[n]);
            el.dispatchEvent(new Event('input',{bubbles:true}));
        } else if (post.op===3) {
            if (r.allowed[n]!=='click' || !el || el.disabled || !el.getClientRects().length) return null;
            el.dispatchEvent(new MouseEvent('mouseover',{bubbles:true}));
        } else if (post.op===4) {
            window.scrollTo(post.sx || 0,post.sy || 0);
        } else return null;
        sequence=post.seq; dirty=true;
        return poll(rev,post.g);
    };
    var edits = Promise.resolve();
    PT.liveUpdate = function(post) {
        var next = edits.then(function() { return PT.update(post, pollPictures); });
        edits = next.catch(function() {});
        return next;
    };
    PT.rasters = async function(ids) {
        var docOptions = options, pngs = await rasters(ids), bytes = 0;
        if (docOptions === options) for (var pic of pngs) {
            if (bytes + pic.png.length > 2 * 1024 * 1024) break;
            initialPictures.set(pic.id, pic.png);
            bytes += pic.png.length;
        }
        return pngs;
    };
    PT.act = act;
    PT.settled = settled;
})();
