// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/core/library.h"
#include "../src/core/transfer.h"
#include "../src/core/backup.h"
#include "../src/core/hbcatalog.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
static int failures, exclusions;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
static void log_skip(const char *fmt, ...) { if (strstr(fmt,"skipped")) exclusions++; }
static void app(const char *id, const char *title)
{
    char path[300]; unsigned char buf[256] = {0};
    snprintf(path,sizeof path,"build/hb-fixture/app/%s/sce_sys/param.sfo",id);
    CHECK(sx_mkdir_parent(path) == 0);
    sx_put32(buf,0x46535000u);sx_put32(buf+4,0x101);sx_put32(buf+8,36);sx_put32(buf+12,44);sx_put32(buf+16,1);
    sx_put16(buf+22,0x0204);sx_put32(buf+24,(uint32_t)strlen(title)+1);sx_put32(buf+28,128);
    memcpy(buf+36,"TITLE",6);memcpy(buf+44,title,strlen(title)+1);
    FILE *f=fopen(path,"wb");CHECK(f!=NULL);if(f){CHECK(fwrite(buf,1,44+strlen(title)+1,f)==44+strlen(title)+1);fclose(f);}
    snprintf(path,sizeof path,"build/hb-fixture/data/%s",id);CHECK(sx_mkdir_p(path)==0);
}
static void write_text(const char *path,const char *text)
{
    CHECK(sx_mkdir_parent(path)==0);FILE *f=fopen(path,"wb");CHECK(f!=NULL);
    if(f){CHECK(fwrite(text,1,strlen(text),f)==strlen(text));fclose(f);}
}
static int text_is(const char *path,const char *text)
{
    char buf[100]={0};FILE *f=fopen(path,"rb");if(!f)return 0;fread(buf,1,sizeof buf-1,f);fclose(f);return !strcmp(buf,text);
}
static void test_data_layouts(void)
{
    app("ACGC00001","Animal Crossing Vita");app("STAR00001","Stardew Valley Enhanced");
    write_text("build/hb-fixture/save/ACGC00001/system.dat","metadata");
    write_text("build/hb-fixture/save/STAR00001/system.dat","metadata");
    write_text("build/hb-fixture/data/AnimalCrossing/saves/card_a/town.dat","town");
    write_text("build/hb-fixture/data/AnimalCrossing/rom/game.iso","asset");
    write_text("build/hb-fixture/data/StardewValley/Saves/Farm_1/SaveGameInfo","farm");
    write_text("build/hb-fixture/data/StardewValley/Content/asset.xnb","asset");
    write_text("build/hb-fixture/save/GAME00001/system.dat","native");
    write_text("build/hb-fixture/data/GAME00001/save/a.dat","a");
    write_text("build/hb-fixture/data/GAME00001/saves/b.dat","b");
    write_text("build/hb-fixture/data/GAME00001/progress.sav","progress");
    write_text("build/hb-fixture/data/GAME00001/Save.Bin","binary save");
    write_text("build/hb-fixture/data/GAME00001/assets.bin","binary resource");
    write_text("build/hb-fixture/data/GAME00001/texture.dat","resource");
    write_text("build/hb-fixture/save/OTHER0001/progress.dat","other");
    const char *roots[]={"build/hb-fixture/app"};sx_game *g=NULL;size_t n=0;sx_kv *kv=sx_kv_new();
    CHECK(sx_library_scan_homebrew(kv,NULL,0,roots,1,"build/hb-fixture/save","build/hb-fixture/data",&g,&n)==SX_OK);
    int saw_ac=0,saw_sd=0,saw_mixed=0;
    for(size_t i=0;i<n;i++) {
        if(!strcmp(g[i].title_id,"ACGC00001")) {saw_ac=1;CHECK(g[i].n_members==1 && !strcmp(g[i].members[0],"AnimalCrossing/saves"));CHECK(sx_game_install_depth(&g[i])==0);}
        if(!strcmp(g[i].title_id,"STAR00001")) {saw_sd=1;CHECK(g[i].n_members==1 && !strcmp(g[i].members[0],"StardewValley/Saves"));}
        if(!strcmp(g[i].title_id,"GAME00001")) {
            saw_mixed=1;CHECK(g[i].n_members==4);CHECK(!strcmp(g[i].base,"build/hb-fixture/data"));CHECK(sx_game_install_depth(&g[i])==0);
            uint32_t files=0;uint8_t hash[32];
            CHECK(sx_tree_hash_members(g[i].base,(const char *const *)g[i].members,g[i].n_members,NULL,NULL,hash,NULL,&files)==SX_OK && files==4);
            char archive[1024];int made=0;sx_datetime dt={2026,12,2,15,0,0};
            CHECK(sx_backup_create("build/hb-fixture/backups",&g[i],&dt,0,"test",0,&made,archive,sizeof archive)==SX_OK && made);
            write_text("build/hb-fixture/data/GAME00001/progress.sav","changed");
            dt.sec++;
            CHECK(sx_backup_restore("build/hb-fixture/backups","test",&dt,archive,&g[i],NULL)==SX_OK);
            CHECK(text_is("build/hb-fixture/data/GAME00001/progress.sav","progress"));
            CHECK(text_is("build/hb-fixture/data/GAME00001/texture.dat","resource"));
            CHECK(text_is("build/hb-fixture/data/GAME00001/assets.bin","binary resource"));
            CHECK(text_is("build/hb-fixture/save/OTHER0001/progress.dat","other"));
            CHECK(text_is("build/hb-fixture/save/GAME00001/system.dat","native")); /* ignored by Homebrew backup/restore */
            CHECK(text_is("build/hb-fixture/data/AnimalCrossing/rom/game.iso","asset"));
        }
    }
    CHECK(saw_ac && saw_sd && saw_mixed);sx_library_free(g,n);sx_kv_free(kv);
    /* Known ports accept a direct .SAV or save/ variant without packing assets. */
    CHECK(sx_remove_tree("build/hb-fixture/data/AnimalCrossing/saves")==0);
    write_text("build/hb-fixture/data/AnimalCrossing/town.SAV","old layout");
    kv=sx_kv_new();
    CHECK(sx_library_scan_homebrew(kv,NULL,0,roots,1,"build/hb-fixture/save","build/hb-fixture/data",&g,&n)==SX_OK);
    saw_ac=0;
    for(size_t i=0;i<n;i++)if(!strcmp(g[i].title_id,"ACGC00001")){saw_ac=1;CHECK(g[i].n_members==1 && !strcmp(g[i].members[0],"AnimalCrossing/town.SAV"));}
    CHECK(saw_ac);sx_library_free(g,n);sx_kv_free(kv);
}
static void test_catalog(void)
{
    CHECK(sx_hb_catalog_load("app/homebrew-catalog.txt")==0);size_t n=sx_hb_catalog_count();CHECK(n>1000);
    sx_kv *kv=sx_kv_new();
    const char *ids[]={"CTMANAGER","SKGTLSE12","SKGYAMT01","SWITCHFIN","SKGD3PL0Y"};
    for(size_t i=0;i<sizeof ids/sizeof ids[0];i++) CHECK(sx_hb_is_hidden(kv,ids[i],"Renamed utility"));
    CHECK(sx_hb_catalog_type("ACGC00001")==2);CHECK(!sx_hb_is_hidden(kv,"ACGC00001","Animal Crossing Vita"));
    CHECK(sx_hb_catalog_type("DSVITA000")==5 && !sx_hb_is_hidden(kv,"DSVITA000","DSVita"));
    CHECK(sx_hb_set_hidden(kv,"DSVITA000",1)==0 && sx_hb_is_hidden(kv,"DSVITA000","DSVita"));
    CHECK(sx_hb_set_hidden(kv,"CTMANAGER",0)==0 && !sx_hb_is_hidden(kv,"CTMANAGER","Renamed"));
    write_text("build/hb-fixture/corrupt.txt","SSAD-HB-CATALOG 1\nBAD=9\n");
    CHECK(sx_hb_catalog_load("build/hb-fixture/corrupt.txt")!=0 && sx_hb_catalog_count()==n);
    CHECK(sx_hb_catalog_load("build/hb-fixture/missing.txt")!=0 && sx_hb_catalog_count()==n);
    write_text("build/hb-fixture/duplicate.txt","SSAD-HB-CATALOG 1\nSAME00001=1\nSAME00001=4\n");
    CHECK(sx_hb_catalog_load("build/hb-fixture/duplicate.txt")!=0 && sx_hb_catalog_count()==n);
    sx_hb_catalog_free();CHECK(sx_hb_catalog_load("build/hb-fixture/missing.txt")!=0 && sx_hb_catalog_count()==0);
    CHECK(sx_hb_is_hidden(kv,"UNKNOWN01","VitaDeploy")); /* missing catalog still has fallback */
    sx_kv_free(kv);
}
static void test_collected_profiles(void)
{
    app("DLTVITA01","Deltarune Vita");app("BSHT00016","Buckshot Roulette");
    app("CELEST001","Celeste");app("MKWTEST01","mkwiita");app("THUG20001","THUG2");
    app("HKVT12222","Hollow Knight Vita");app("DSVITA000","DSVita");app("NFSU2VITA","NFS Underground 2");
    write_text("build/hb-fixture/data/deltarune_saves/1/file.dat","profile1");
    write_text("build/hb-fixture/data/deltarune_saves/2/file.dat","profile2");
    write_text("build/hb-fixture/data/bsht/progress.sav","p");write_text("build/hb-fixture/data/bsht/settings.SAV","s");
    write_text("build/hb-fixture/data/bsht/achievements.sav","a");write_text("build/hb-fixture/data/bsht/extra.sav","e");
    write_text("build/hb-fixture/data/bsht/game.bin","resource");
    write_text("build/hb-fixture/data/Celeste/save/Saves/1.celeste","one");
    write_text("build/hb-fixture/data/Celeste/save/Saves/2.celeste","two");
    write_text("build/hb-fixture/data/mkv/Save.Bin","progress");write_text("build/hb-fixture/data/mkv/assets.bin","resource");
    write_text("build/hb-fixture/data/thug2-vita/save/career.dat","career");
    write_text("build/hb-fixture/data/thug2-vita/save/parks/park.dat","park");
    write_text("build/hb-fixture/data/thug2/Data/scripts.dat","resource");
    write_text("build/hb-fixture/data/HollowKnight/saves/user1.dat","knight1");
    write_text("build/hb-fixture/data/HollowKnight/saves/user2.dat","knight2");
    write_text("build/hb-fixture/data/dsvita/saves/rom1.sav","ds1");
    write_text("build/hb-fixture/data/dsvita/saves/rom2.sav","ds2");
    for(int i=0;i<128;i++){char path[200];snprintf(path,sizeof path,"build/hb-fixture/data/dsvita/saves/game%03d.sav",i);write_text(path,"ds save");}
    /* Representative NFSU2 root only: the user's exact parent is unconfirmed. */
    write_text("build/hb-fixture/data/NFSU2VITA/SAVEGAMES/1/profile.dat","nfs1");
    write_text("build/hb-fixture/data/NFSU2VITA/SAVEGAMES/2/profile.dat","nfs2");
    write_text("build/hb-fixture/save/ONLYUSER1/progress.sav","must not be discovered");
    app("ONLYUSER1","No Data Here");CHECK(sx_remove_tree("build/hb-fixture/data/ONLYUSER1")==0);
    const char *roots[]={"build/hb-fixture/app"};sx_game *games=NULL;size_t n=0;sx_kv *kv=sx_kv_new();int seen=0;
    CHECK(sx_hb_catalog_load("app/homebrew-catalog.txt")==0);
    CHECK(sx_library_scan_homebrew(kv,NULL,0,roots,1,"build/hb-fixture/save","build/hb-fixture/data",&games,&n)==SX_OK);
    const char *ids[]={"DLTVITA01","BSHT00016","CELEST001","MKWTEST01","THUG20001","HKVT12222","DSVITA000","NFSU2VITA"};
    const char *member[]={"deltarune_saves","","Celeste/save/Saves","mkv/Save.Bin","thug2-vita/save","HollowKnight/saves","dsvita/saves","NFSU2VITA/SAVEGAMES"};
    for(size_t i=0;i<n;i++) {
        CHECK(strcmp(games[i].title_id,"ONLYUSER1")!=0);
        for(size_t k=0;k<8;k++)if(!strcmp(games[i].title_id,ids[k])) {
            seen++;CHECK(!strcmp(games[i].base,"build/hb-fixture/data"));
            if(k==1)CHECK(games[i].n_members==4);else CHECK(games[i].n_members==1 && !strcmp(games[i].members[0],member[k]));
            uint8_t hash[32];uint32_t files=0;
            CHECK(sx_tree_hash_members(games[i].base,(const char *const *)games[i].members,games[i].n_members,NULL,NULL,hash,NULL,&files)==SX_OK);
            CHECK(files==(k==1?4u:k==3?1u:k==6?130u:2u));
            char zip[1024];int made=0;sx_datetime dt={2026,12,2,17,0,0};
            CHECK(sx_backup_create("build/hb-fixture/collected-backups",&games[i],&dt,0,"test",0,&made,zip,sizeof zip)==SX_OK && made);
            uint32_t packed=0;CHECK(sx_zip_info(zip,SX_BACKUP_META,&packed,NULL)==SX_OK && packed==files);
        }
    }
    CHECK(seen==8);sx_library_free(games,n);sx_kv_free(kv);sx_hb_catalog_free();
}
static void test_hollow_knight_root(void)
{
    printf("Hollow Knight root DAT profiles and backups\n");
    CHECK(sx_remove_tree("build/hb-fixture/data/HollowKnight")==0);
    const char *names[]={"user1.dat","user1.dat.bak1","user1_1.4.2.4.dat","USER2.DAT","user2.dat.bak12"};
    const char *contents[]={"slot one","backup one","versioned one","slot two","backup two"};
    const char *excluded[]={"resources.dat","user.dat","user_settings.dat","user1.dat.tmp","user1.dat.bak","user1.dat.bak1.tmp","user1_.dat","user1_1..4.dat","user1.dat.bak-1"};
    char path[300];
    for(size_t i=0;i<sizeof names/sizeof names[0];i++) {
        snprintf(path,sizeof path,"build/hb-fixture/data/HollowKnight/%s",names[i]);write_text(path,contents[i]);
    }
    for(size_t i=0;i<sizeof excluded/sizeof excluded[0];i++) {
        snprintf(path,sizeof path,"build/hb-fixture/data/HollowKnight/%s",excluded[i]);write_text(path,"resource");
    }
    CHECK(sx_mkdir_p("build/hb-fixture/data/HollowKnight/user3.dat")==0); /* directory, not a save file */
    write_text("build/hb-fixture/data/GAME00001/user1.dat","other game resource");
    const char *roots[]={"build/hb-fixture/app"};sx_game *games=NULL;size_t n=0;sx_kv *kv=sx_kv_new();int seen=0;
    CHECK(sx_library_scan_homebrew(kv,NULL,0,roots,1,"build/hb-fixture/save","build/hb-fixture/data",&games,&n)==SX_OK);
    for(size_t i=0;i<n;i++) {
        sx_game *g=&games[i];
        if(!strcmp(g->title_id,"GAME00001")) {
            for(size_t m=0;m<g->n_members;m++)CHECK(strcmp(g->members[m],"GAME00001/user1.dat")!=0);
        }
        if(strcmp(g->title_id,"HKVT12222"))continue;
        seen++;CHECK(g->n_members==5);
        for(size_t k=0;k<sizeof names/sizeof names[0];k++) {
            char member[200];int found=0;snprintf(member,sizeof member,"HollowKnight/%s",names[k]);
            for(size_t m=0;m<g->n_members;m++)if(!strcmp(g->members[m],member))found++;
            CHECK(found==1);
        }
        char zip[1024];int made=0;sx_datetime dt={2026,12,3,14,0,0};uint32_t packed=0;
        CHECK(sx_backup_create("build/hb-fixture/hollow-backups",g,&dt,0,"test",0,&made,zip,sizeof zip)==SX_OK && made);
        CHECK(sx_zip_info(zip,SX_BACKUP_META,&packed,NULL)==SX_OK && packed==5);
        for(size_t k=0;k<sizeof names/sizeof names[0];k++) {
            snprintf(path,sizeof path,"build/hb-fixture/data/HollowKnight/%s",names[k]);write_text(path,"changed");
        }
        dt.sec++;
        CHECK(sx_backup_restore("build/hb-fixture/hollow-backups","test",&dt,zip,g,NULL)==SX_OK);
        for(size_t k=0;k<sizeof names/sizeof names[0];k++) {
            snprintf(path,sizeof path,"build/hb-fixture/data/HollowKnight/%s",names[k]);CHECK(text_is(path,contents[k]));
        }
        for(size_t k=0;k<sizeof excluded/sizeof excluded[0];k++) {
            snprintf(path,sizeof path,"build/hb-fixture/data/HollowKnight/%s",excluded[k]);CHECK(text_is(path,"resource"));
        }
    }
    CHECK(seen==1);sx_library_free(games,n);sx_kv_free(kv);
}
int main(void)
{
    sx_kv *kv=sx_kv_new();CHECK(kv!=NULL);
    const char *names[]={"Custom Theme Manager","CUSTOM_THEMES-MANAGER","custom.theme.manager  ","iTLS-Enso","iTSL-Enso","YAMT-installer","SwitchFin","VitaDeploy"};
    for(size_t i=0;i<sizeof names/sizeof names[0];i++) CHECK(sx_hb_is_hidden(kv,"TEST00001",names[i]));
    CHECK(!sx_hb_is_hidden(kv,"GAME00001","Theme Park"));
    CHECK(!sx_hb_is_hidden(kv,"GAME00001","Dungeon Manager"));
    CHECK(!sx_hb_is_hidden(kv,"GAME00001","Custom Theme Manager Adventures"));
    CHECK(sx_hb_is_hidden(kv,"SSAD00001","Renamed"));CHECK(sx_hb_is_hidden(kv,"SXDB00001","Renamed"));
    CHECK(sx_hb_set_hidden(kv,"THEME0001",0)==0);CHECK(!sx_hb_is_hidden(kv,"THEME0001","Custom Theme Manager"));
    CHECK(sx_hb_set_hidden(kv,"THEME0001",1)==0);CHECK(!strcmp(sx_hb_hide_reason(kv,"THEME0001","Custom Theme Manager"),"hidden by user"));
    CHECK(sx_remove_tree("build/hb-fixture")==0);
    app("THEME0001","Custom Theme Manager");app("ITLS00001","iTLS-Enso");app("YAMT00001","YAMT-installer");
    app("SWFIN0001","SwitchFin");app("VDEP00001","VitaDeploy");app("GAME00001","Dungeon Manager");
    const char *roots[]={"build/hb-fixture/app"};sx_game *g=NULL;size_t n=0;
    CHECK(sx_library_scan_homebrew_logged(kv,NULL,0,roots,1,"build/hb-fixture/save","build/hb-fixture/data",&g,&n,log_skip)==SX_OK);
    CHECK(n==1 && !strcmp(g[0].title_id,"GAME00001"));CHECK(exclusions==5);sx_library_free(g,n);
    CHECK(sx_hb_set_hidden(kv,"SWFIN0001",0)==0);
    CHECK(sx_kv_save(kv,"build/hb-fixture/config.ini")==0);sx_kv_free(kv);kv=sx_kv_new();CHECK(sx_kv_load(kv,"build/hb-fixture/config.ini")==0);
    CHECK(!sx_hb_is_hidden(kv,"SWFIN0001","SwitchFin"));
    CHECK(sx_library_scan_homebrew(kv,NULL,0,roots,1,"build/hb-fixture/save","build/hb-fixture/data",&g,&n)==SX_OK && n==2);
    sx_library_free(g,n);sx_kv_free(kv);
    kv=sx_kv_new();const char *members[]={"VDEP00001"};
    CHECK(sx_hb_profile_set(kv,"VDEP00001","VitaDeploy","build/hb-fixture/data",members,1)==0);
    CHECK(!sx_hb_is_hidden(kv,"VDEP00001","VitaDeploy")); /* explicit profile is a manual inclusion */
    CHECK(sx_hb_set_hidden(kv,"VDEP00001",1)==0);
    CHECK(sx_library_scan_homebrew(kv,NULL,0,roots,1,"build/hb-fixture/save","build/hb-fixture/data",&g,&n)==SX_OK && n==1);
    sx_library_free(g,n);sx_kv_free(kv);
    test_data_layouts();test_catalog();test_collected_profiles();test_hollow_knight_root();
    printf("homebrew classification and data paths: %s (%d failures)\n",failures?"FAILED":"PASSED",failures);return failures!=0;
}
