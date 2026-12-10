#!/bin/bash
# web-mutations.sh [TREE] - mutations of src/web.c's Antikythera half (routes, the post as JSON) that tests/web.c must
# catch: each line "caught". A developer's check (gcc or clang, any host).
T=$(cd "${1:-.}" && pwd); W=$(mktemp -d); CC=${CC:-cc}
trap 'rm -rf "$W"' EXIT
failed=0
build() { "$CC" -std=c11 -D_DARWIN_C_SOURCE -D_GNU_SOURCE -O1 -w -I"$T/include" "$T/tests/web.c" "$1" -o "$W/t"; }
build "$T/src/web.c" && "$W/t" >/dev/null || { echo "the unmutated tree fails"; exit 1; }
m() {
  sed "$1" "$T/src/web.c" > "$W/web.c" || exit 1
  if cmp -s "$W/web.c" "$T/src/web.c"; then echo "NOT APPLIED: $1"; failed=1
  elif ! build "$W/web.c"; then echo "BUILD FAILED: $1"; failed=1
  elif "$W/t" >/dev/null 2>&1; then echo "MISSED: $1"; failed=1
  else echo "caught: $1"; fi
}
m 's/if (n == 16)/if (n == 17)/'
m 's/return n > 0;/return 1;/'
m 's/if (!get || pt_web_header(q, "X-Requested-With") || pt_web_header(q, "Range"))/if (!get || pt_web_header(q, "X-Requested-With"))/'
m 's/if (!get || pt_web_header(q, "X-Requested-With") || pt_web_header(q, "Range"))/if (!get || pt_web_header(q, "Range"))/'
m 's/!strncasecmp(dot, not_page\[i\]/!strncmp(dot, not_page[i]/'
m 's/strcspn(path, "?#")/strlen(path)/'
m 's/!strcmp(q->method, "POST") \&\& (p\[0\]/(p[0]/'
m 's/} else if (!get)/} else if (0)/'
m 's/\&\& !strcmp(p, ".png"))/)/'
m 's/number(\&p, 8192, \&r->width) \&\& r->width >= 240/number(\&p, 8192, \&r->width)/'
m 's/number(\&p, 8192, \&r->width)/number(\&p, 99999, \&r->width)/'
m 's/if (strncasecmp(r->back, "http:\/\/", 7) || strpbrk(r->back, "\\r\\n"))/if (strncasecmp(r->back, "http:\/\/", 7))/'
m 's/if (strncasecmp(r->back, "http:\/\/", 7) || strpbrk(r->back, "\\r\\n"))/if (strpbrk(r->back, "\\r\\n"))/'
m 's/out\[o++\] = c ? (char)c : . .;/out[o++] = (char)c;/'
m 's/} else if (c == .+. \&\& plus)/} else if (c == '"'+'"')/'
m 's/ok = ok \&\& !(k == 2 \&\& u < 0x80)/ok = ok \&\& 1/'
m 's/(u >= 0xd800 \&\& u <= 0xdfff)/0/'
m 's/if (c < 0x20 || c == .". || c == .\\\\. || c == 0x7f) {/if (c < 0x20 || c == 0x7f) {/'
m 's/ok = (s\[i + j\] \& 0xc0) == 0x80;/ok = 1;/'
m 's/number(\&d, 1000000000u, \&id) \&\& id) {/number(\&d, 1000000000u, \&id)) {/'
m 's/if (name\[0\] == .n. \&\& !\*d) {/if (name[0] == '"'n'"') {/'
m 's/\&\& numeric \&\& v < 100000) {/\&\& numeric) {/'
m 's/if (!strncmp(value, "change:", 7) \&\& number/if (number/'
exit "$failed"
