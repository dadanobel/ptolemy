#!/bin/bash
# antikythera-mutations.sh [TREE] - mutations of src/antikythera/mirror.js and client.js that tools/antikythera-test.js must catch
# (each line "caught"). Not in the list, being no change of behaviour: dropping the display:none test in walk() - such
# an element has no boxes, so nothing of it is written anyway; the test only saves the walk. A developer's check: Node, playwright, sharp, acorn and Chrome, as the test itself.
T=$(cd "${1:-.}" && pwd); W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
cp -R "$T/src" "$T/tests" "$T/tools" "$W/" || exit 1
( cd "$W" && node tools/antikythera-test.js >/dev/null ) || { echo "the unmutated tree fails"; exit 1; }
failed=0
m() {
  local file="$W/src/antikythera/$1" original="$T/src/antikythera/$1"
  sed "$2" "$original" > "$file" || exit 1
  if cmp -s "$file" "$original"; then echo "NOT APPLIED: $2"; failed=1
  elif ! node --check "$file"; then echo "INVALID JS: $2"; failed=1
  elif (cd "$W" && node tools/antikythera-test.js >/dev/null 2>&1); then echo "MISSED: $2"; failed=1
  else echo "caught: $2"; fi
  cp "$original" "$file"
}
m mirror.js "s/return 'left:' + px(r.left - ctx.x) + ';top:' + px(r.top - ctx.y)/return 'left:' + px(r.left) + ';top:' + px(r.top - ctx.y)/"
m mirror.js "s/inner = { x: r.left + bl - el.scrollLeft, y: r.top + bt - el.scrollTop };/inner = { x: r.left, y: r.top + 40 };/"
m mirror.js "s/kids.layered = true;/;/"
m mirror.js "s/z = s.zIndex === 'auto' || !+s.zIndex ? 1 : +s.zIndex < 0 ? +s.zIndex : +s.zIndex + 1;/z = 1;/"
m mirror.js "s/var list = given.length ? given : Array.prototype.slice.call((el.shadowRoot || el).childNodes);/var list = Array.prototype.slice.call(el.childNodes);/"
m mirror.js "s/el.tagName === 'SLOT' \&\& el.assignedNodes ? el.assignedNodes({ flatten: true }) : \[\]/[]/"
m mirror.js "s/var undo = pseudo(body);/var undo = function () {};/; s/, undo = pseudo(body);/, undo = function () {};/"
m mirror.js "s/return t === 'uppercase' ? text.toUpperCase()/return t === 'uppercase' ? text/"
m mirror.js "s/out.push(cur = { a: a, b: b, left: q.left, top: q.top, right: q.right, bottom: q.bottom });/if (!cur) out.push(cur = { a: a, b: b, left: q.left, top: q.top, right: q.right, bottom: q.bottom }); else cur.b = b;/"
m mirror.js "s/if (bg)\$/if (false)/"
m mirror.js "s/Object.getOwnPropertyDescriptor(proto, 'value').set.call(el, v);/;/"
m mirror.js "s/target.dispatchEvent(new MouseEvent('click', o));/;/"
m mirror.js "s/last.form.requestSubmit ? last.form.requestSubmit() : last.form.submit();/;/"
m mirror.js "s/el.checked !== !!checks\[n\]/el.checked \&\& !checks[n]/"
m mirror.js "s/if (el.selectedIndex !== want \&\& want >= 0 \&\& want < el.options.length) {/if (false) {/"
m mirror.js "s/if (href \&\& \/^https?:\/i.test(el.href) \&\& href.charAt(0) !== '#')/if (href)/"
m mirror.js "s/return cs.cursor === 'pointer' \&\& !parentPointer ? 'click' : null;/return null;/"
m mirror.js "s/(role \&\& \/^(button|link|tab/(false \&\& \/^(button|link|tab/"
m client.js "s/k = w \/ (w + d\[i\]);/k = 1;/"
m client.js "s/d\[i\] = w ? s\[i\].offsetWidth - w : 0;/d[i] = 0;/"
m client.js "s/var p = document.getElementById('pt')/let p = document.getElementById('pt')/"
exit "$failed"
