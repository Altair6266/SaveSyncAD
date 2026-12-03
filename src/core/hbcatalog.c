// SPDX-License-Identifier: GPL-3.0-or-later
#include "hbcatalog.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAX_ENTRIES 4096
typedef struct { char id[16]; unsigned char type; } entry;
static entry *catalog;
static size_t count;
static int cmp(const void *a,const void *b) { return strcmp(((const entry *)a)->id,((const entry *)b)->id); }
void sx_hb_catalog_free(void) { free(catalog);catalog=NULL;count=0; }
size_t sx_hb_catalog_count(void) { return count; }
int sx_hb_catalog_type(const char *id)
{
    if (!id || !catalog || strlen(id)>=16) return 0;
    entry key={0};strcpy(key.id,id);
    const entry *e=bsearch(&key,catalog,count,sizeof *catalog,cmp);return e?e->type:0;
}
int sx_hb_catalog_load(const char *path)
{
    FILE *f=fopen(path,"r");if(!f)return -1;
    char line[128];entry *v=NULL;size_t n=0,cap=0,lines=0;int rc=-1;
    if(!fgets(line,sizeof line,f) || (strcmp(line,"SSAD-HB-CATALOG 1\n") && strcmp(line,"SSAD-HB-CATALOG 1\r\n")))goto end;
    while(fgets(line,sizeof line,f)) {
        if(++lines>8192)goto end; /* bound even a malformed file made only of comments */
        size_t len=strlen(line);if(len==sizeof line-1 && line[len-1]!='\n')goto end;
        while(len && (line[len-1]=='\r'||line[len-1]=='\n'))line[--len]=0;
        if(!len||line[0]=='#')continue;
        char *eq=strchr(line,'=');if(!eq||eq==line||eq-line>=16||strlen(eq+1)!=1||!strchr("1245",eq[1]))goto end;
        *eq=0;
        for(char *p=line;*p;p++)if(!((*p>='A'&&*p<='Z')||(*p>='a'&&*p<='z')||(*p>='0'&&*p<='9')||*p=='_'||*p=='-'))goto end;
        if(n==MAX_ENTRIES)goto end;
        if(n==cap){size_t nc=cap?cap*2:128;entry *nv=realloc(v,nc*sizeof *v);if(!nv)goto end;v=nv;cap=nc;}
        memset(&v[n],0,sizeof *v);strcpy(v[n].id,line);v[n++].type=(unsigned char)(eq[1]-'0');
    }
    if(ferror(f)||!n)goto end;
    qsort(v,n,sizeof *v,cmp);
    for(size_t i=1;i<n;i++)if(!strcmp(v[i-1].id,v[i].id))goto end;
    sx_hb_catalog_free();catalog=v;count=n;v=NULL;rc=0;
end:
    free(v);fclose(f);return rc;
}
