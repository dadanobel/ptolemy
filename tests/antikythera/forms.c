/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "web.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
int main(void) {
    size_t n=0;
    PtWebRequest q={.method="POST",.target="/_pt/l/c0de",.headers=3,
        .name={"Host","Content-Type","Content-Length"},.value={"fixture.test","application/x-www-form-urlencoded","64"}};
    PtWebRoute r;
    assert(pt_web_route(&q,&r)==PT_WEB_LIVE && pt_web_form_length(&q,&n) && n==64);
    q.method="GET"; assert(pt_web_route(&q,&r)==PT_WEB_BAD); q.method="POST";
    const char *invalid[]={"","0","999999999999","+1","3x"," 1","1,2"};
    for (unsigned i=0;i<sizeof invalid/sizeof *invalid;i++) {
        q.value[2]=(char *)invalid[i];assert(!pt_web_form_length(&q,&n));
    }
    q.value[2]="1048576"; assert(pt_web_form_length(&q,&n));
    q.name[3]="Content-Length";q.value[3]="2";q.headers=4;assert(!pt_web_form_length(&q,&n));
    q.name[3]="Transfer-Encoding";assert(!pt_web_form_length(&q,&n));
    q.headers=3;q.value[1]="text/plain";assert(!pt_web_form_length(&q,&n));
    q.value[1]="application/x-www-form-urlencoded; charset=UTF-8"; assert(pt_web_form_length(&q,&n));
    q.value[1]="application/x-www-form-urlencoded; charset=latin-1"; assert(!pt_web_form_length(&q,&n));
    q.value[1]="application/x-www-form-urlencodedX"; assert(!pt_web_form_length(&q,&n));
    const char *tok="auth=0123456789abcdef0123456789abcdef&g=2&rev=4";
    char *j=pt_web_post_json((const uint8_t*)tok,strlen(tok));
    assert(j && strstr(j,"\"rev\":4") && strstr(j,"\"g\":2"));free(j);
    assert(!pt_web_post_json((const uint8_t*)"auth=short",10));
    puts("PASS typed form, live method, framing and capability fields");
}
