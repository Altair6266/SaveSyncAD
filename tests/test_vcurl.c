// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/vita/vcurl.h"
#include <curl/curl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef size_t (*io_fn)(char *, size_t, size_t, void *);
typedef int (*progress_fn)(void *, curl_off_t, curl_off_t, curl_off_t, curl_off_t);
struct fake_curl {
    int connected, post; const char *url, *body; curl_off_t body_len;
    void *read_data, *write_data, *header_data, *progress_data;
    io_fn read, write, header; progress_fn progress;
};
static int failures, inits, cleanups, resets, requests, progress_calls;
static CURL *last;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
CURLcode curl_global_init(long f) { (void)f; return 0; }
void curl_global_cleanup(void) {}
curl_version_info_data *curl_version_info(int v) { (void)v; return NULL; }
CURL *curl_easy_init(void) { inits++; last = calloc(1, sizeof *last); return last; }
void curl_easy_reset(CURL *h) { int connected = h->connected; memset(h, 0, sizeof *h); h->connected = connected; resets++; }
void curl_easy_cleanup(CURL *h) { cleanups++; free(h); last = NULL; }
CURLcode curl_easy_setopt(CURL *h, int opt, ...)
{
    va_list a; va_start(a,opt);
    switch(opt) {
    case CURLOPT_URL: h->url = va_arg(a,const char *); break;
    case CURLOPT_POST: h->post = (int)va_arg(a,long); break;
    case CURLOPT_POSTFIELDS: h->body = va_arg(a,const char *); break;
    case CURLOPT_POSTFIELDSIZE_LARGE: h->body_len = va_arg(a,curl_off_t); break;
    case CURLOPT_READFUNCTION: h->read = va_arg(a,io_fn); break;
    case CURLOPT_WRITEFUNCTION: h->write = va_arg(a,io_fn); break;
    case CURLOPT_HEADERFUNCTION: h->header = va_arg(a,io_fn); break;
    case CURLOPT_XFERINFOFUNCTION: h->progress = va_arg(a,progress_fn); break;
    case CURLOPT_READDATA: h->read_data = va_arg(a,void *); break;
    case CURLOPT_WRITEDATA: h->write_data = va_arg(a,void *); break;
    case CURLOPT_HEADERDATA: h->header_data = va_arg(a,void *); break;
    case CURLOPT_XFERINFODATA: h->progress_data = va_arg(a,void *); break;
    }
    va_end(a); return 0;
}
CURLcode curl_easy_getinfo(CURL *h,int info,...)
{
    va_list a; va_start(a,info);
    if (info == CURLINFO_TOTAL_TIME || info == CURLINFO_APPCONNECT_TIME) *va_arg(a,double *) = .01;
    else *va_arg(a,long *) = info == CURLINFO_RESPONSE_CODE ? 200 : info == CURLINFO_NUM_CONNECTS ? !h->connected : 0;
    va_end(a); return 0;
}
CURLcode curl_easy_perform(CURL *h)
{
    requests++;
    CHECK(h->url && h->header && h->write);
    if (h->progress && h->progress(h->progress_data,2,1,0,0)) return CURLE_ABORTED_BY_CALLBACK;
    if (!strcmp(h->url,"https://test/upload")) {
        char b[8] = {0}; CHECK(h->post && h->read && !h->body);
        CHECK(h->read(b,1,7,h->read_data) == 4 && !strcmp(b,"file"));
    } else if (!strcmp(h->url,"https://test/memory")) {
        CHECK(h->post && h->body && h->body_len == 4 && !memcmp(h->body,"body",4)); CHECK(!h->read);
    } else { CHECK(!h->post && !h->read && !h->body); }
    char header[] = "DrOpBoX-ApI-ReSuLt: {\"rev\":\"abc\"}\r\n";
    CHECK(h->header(header,1,strlen(header),h->header_data) == strlen(header));
    char body[] = "ok";
    if (h->write(body,1,2,h->write_data) != 2) return CURLE_WRITE_ERROR;
    h->connected = 1; return 0;
}
const char *curl_easy_strerror(CURLcode rc) { (void)rc; return "test error"; }
struct curl_slist *curl_slist_append(struct curl_slist *h,const char *s)
{
    struct curl_slist *n = calloc(1,sizeof *n); n->data = malloc(strlen(s)+1); strcpy(n->data,s);
    if (!h) return n;
    struct curl_slist *p = h; while(p->next) p=p->next; p->next=n; return h;
}
void curl_slist_free_all(struct curl_slist *h) { while(h) { struct curl_slist *n=h->next; free(h->data); free(h); h=n; } }
static int progress(uint64_t d,uint64_t t,void *u) { (void)d;(void)t; progress_calls++; return u != NULL; }
int main(void)
{
    CHECK(vc_init(NULL,NULL) == 0);
    vc_req q = {0}; vc_resp r;
    q.method="GET"; q.url="https://test/get"; q.progress=progress;
    CHECK(vc_perform(&q,&r) == 0); CHECK(r.status == 200 && r.len == 2 && !strcmp((char *)r.body,"ok"));
    CHECK(!strcmp(r.api_result,"{\"rev\":\"abc\"}")); vc_free(&r);
    CHECK(last && !last->url && !last->write && !last->progress && !last->header_data); /* no dangling stack pointers */
    q.progress=NULL; CHECK(vc_perform(&q,&r) == 0); vc_free(&r);
    CHECK(inits == 1 && cleanups == 0 && progress_calls == 1 && resets == 2);
    FILE *f=fopen("build/curl-upload.bin","wb"); CHECK(f!=NULL); if(f){fputs("file",f);fclose(f);}
    q.method="POST";q.url="https://test/upload";q.upload_path="build/curl-upload.bin";
    CHECK(vc_perform(&q,&r) == 0);vc_free(&r);
    q.upload_path=NULL;q.url="https://test/memory";q.body="body";q.body_len=4;
    CHECK(vc_perform(&q,&r) == 0);vc_free(&r);
    q=(vc_req){0};q.method="GET";q.url="https://test/get";q.download_path="build/curl-download.bin";
    CHECK(vc_perform(&q,&r) == 0 && !r.body);vc_free(&r);
    q.download_path=NULL;q.progress=progress;q.user=&q;
    CHECK(vc_perform(&q,&r) == VC_ERR_ABORTED);vc_free(&r);
    q.progress=NULL;q.user=NULL;CHECK(vc_perform(&q,&r) == 0);vc_free(&r);
    CHECK(inits == 1 && cleanups == 0 && progress_calls == 2);
    vc_disconnect();CHECK(cleanups == 1);
    CHECK(vc_perform(&q,&r) == 0);vc_free(&r);CHECK(inits == 2);
    vc_term();CHECK(cleanups == 2);
    CHECK(vc_perform(&q,&r) == CURLE_FAILED_INIT);
    printf("vcurl lifecycle: %s (%d failures, %d requests)\n",failures?"FAILED":"PASSED",failures,requests);
    return failures != 0;
}
