/* Deterministic out-of-order/403/cancel fixtures around the actual installer
 * and SD worker. The transport itself has a separate real HTTPS overlap test.
 */
#define steam_cdn_create fixture_pool_create
#define steam_cdn_start fixture_pool_start
#define steam_cdn_pump fixture_pool_pump
#define steam_cdn_take fixture_pool_take
#define steam_cdn_metrics fixture_pool_metrics
#define steam_cdn_cancel fixture_pool_cancel
#define steam_cdn_destroy fixture_pool_destroy
#define main serial_fixture_main
#include "steam_install_host.c"
#undef main
struct pool_request {
  char url[2048];
  unsigned char *buffer;
  size_t capacity;
  int active, done, connected;
  struct steam_cdn_result result;
};
struct steam_cdn {
  unsigned int count;
  struct pool_request jobs[STEAM_CDN_MAX_REQUESTS];
  struct steam_cdn_metrics metrics;
};
struct steam_cdn *fixture_pool_create(unsigned int count) {
  struct steam_cdn *p = calloc(1, sizeof(*p));
  assert(p && count <= STEAM_CDN_MAX_REQUESTS);
  p->count = count;
  return p;
}
int fixture_pool_start(struct steam_cdn *p, unsigned int slot, const char *url,
                       unsigned char *buffer, size_t capacity) {
  unsigned int i, active = 0;
  struct pool_request *r = &p->jobs[slot];
  assert(slot < p->count && !r->active && !r->done);
  snprintf(r->url, sizeof(r->url), "%s", url);
  r->buffer = buffer;
  r->capacity = capacity;
  r->active = 1;
  if (!r->connected) {
    r->connected = 1;
    ++p->metrics.connections;
  }
  for (i = 0; i < p->count; ++i)
    if (p->jobs[i].active)
      ++active;
  if (active > p->metrics.peak_active)
    p->metrics.peak_active = active;
  return 1;
}
int fixture_pool_pump(struct steam_cdn *p, unsigned int wait) {
  unsigned int i;
  (void)wait;
  for (i = p->count; i-- > 0;)
    if (p->jobs[i].active) {
      struct pool_request *r = &p->jobs[i];
      unsigned int chunk;
      ++requests;
      ++p->metrics.requests;
      p->metrics.request_ms += 10;
      p->metrics.first_byte_ms += 5;
      p->metrics.body_ms += 5;
      r->result = (struct steam_cdn_result){
          .slot = i,
          .http = auth_required && !strstr(r->url, "fixture=test") ? 403 : 200};
      if (r->result.http == 200)
        for (chunk = 0; chunk < 2; ++chunk)
          if (strstr(r->url, hashtext[chunk])) {
            assert(encrypted_size[chunk] <= r->capacity);
            memcpy(r->buffer, encrypted[chunk], encrypted_size[chunk]);
            r->result.bytes = encrypted_size[chunk];
            if(corrupt_forever || corrupt_responses){r->buffer[17]^=1;if(corrupt_responses)--corrupt_responses;}
            if(short_responses){--r->result.bytes;--short_responses;}
            p->metrics.bytes += encrypted_size[chunk];
            break;
          }
      r->active = 0;
      r->done = 1;
    }
  return 1;
}
int fixture_pool_take(struct steam_cdn *p, struct steam_cdn_result *r) {
  unsigned int i;
  for (i = p->count; i-- > 0;)
    if (p->jobs[i].done) {
      *r = p->jobs[i].result;
      p->jobs[i].done = 0;
      return 1;
    }
  return 0;
}
void fixture_pool_metrics(struct steam_cdn *p, struct steam_cdn_metrics *out) {
  *out = p->metrics;
}
void fixture_pool_cancel(struct steam_cdn *p) {
  unsigned int i;
  for (i = 0; i < p->count; ++i) {
    p->jobs[i].active = p->jobs[i].done = 0;
    p->jobs[i].buffer = NULL;
    memset(p->jobs[i].url, 0, sizeof(p->jobs[i].url));
  }
}
void fixture_pool_destroy(struct steam_cdn *p) {
  if (p) {
    fixture_pool_cancel(p);
    free(p);
  }
}
static void small_manifest(const char *root,unsigned int files,int mixed){
  unsigned char payload[32768],metadata[128],mapping[1024],chunk[128],sha[20],end[4];
  struct steam_wire_writer pay={payload,sizeof(payload),0,0},meta={metadata,sizeof(metadata),0,0};
  char path[1024],name[128];unsigned int i;FILE *f;
  fixtures(root); /* also constructs both real encrypted CDN chunks */
  for(i=0;i<files;++i){
    struct steam_wire_writer map={mapping,sizeof(mapping),0,0},w={chunk,sizeof(chunk),0,0};
    const unsigned char *bytes=data+(i%2)*64;
    size_t size=mixed&&i==9 ? 128 : mixed&&(i==7||i==8) ? 0 : 64;
    unsigned int part,parts=size==128 ? 2 : size ? 1 : 0;
    snprintf(name,sizeof(name),i ? "tiny/%03u.dat" : "game.exe",i);
    if(mixed==5 && i==1) strcpy(name,UE_THIRD "Intel/TBB/Win64/tbb.dll");
    if(mixed==5 && i==2) strcpy(name,UE_THIRD "Intel/OpenImageDenoise/Win64/OpenImageDenoise.dll");
    if(mixed==4 && i==1) strcpy(name,UE_THIRD "Vorbis/Win64/VS2015/libvorbisfile_64.dll");
    if(mixed){
      if(i==7)strcpy(name,"dir");
      if(i==8)strcpy(name,"dir/empty.dat");
      if(i==9)strcpy(name,"big.dat");
      if(i==10||i==11)strcpy(name,"overlap.dat");
    }
    assert(!mbedtls_sha1_ret(size==128 ? data : bytes,size,sha));
    if(i==8&&mixed==2)memset(sha,0,20);
    steam_wire_bytes(&map,1,name,strlen(name));steam_wire_uint(&map,2,size);
    if(!(i==8&&mixed==3))steam_wire_bytes(&map,5,sha,20);
    if(mixed&&i==7)steam_wire_uint(&map,3,64);
    for(part=0;part<parts;++part){
      unsigned int selected=size==128 ? part : i%2;
      const unsigned char *part_bytes=data+selected*64;
      w=(struct steam_wire_writer){chunk,sizeof(chunk),0,0};
      assert(!mbedtls_sha1_ret(part_bytes,64,sha));
      steam_wire_bytes(&w,1,sha,20);chunk[w.size++]=21;put32(chunk+w.size,(uint32_t)adler32(0,part_bytes,64));w.size+=4;
      steam_wire_uint(&w,3,part*64);steam_wire_uint(&w,4,64);steam_wire_uint(&w,5,encrypted_size[selected]);
      steam_wire_bytes(&map,6,chunk,w.size);
    }
    steam_wire_bytes(&pay,1,mapping,map.size);
  }
  steam_wire_uint(&meta,1,mixed==4 ? 9876 : 124);steam_wire_uint(&meta,2,999);steam_wire_uint(&meta,4,0);steam_wire_uint(&meta,5,files*64);
  snprintf(path,sizeof(path),"%s/steam/manifests/%s",root,
           mixed==4 ? "7654/9876-999.manifest" : "123/124-999.manifest");
  assert(parents(path));f=fopen(path,"wb");assert(f);
  section(f,0x71f617d0,payload,pay.size);section(f,0x1f4812be,metadata,meta.size);section(f,0x1b81b817,sha,20);
  put32(end,0x32c415ab);assert(fwrite(end,1,4,f)==4&&!fclose(f));
}
static void small_installer_tests(void){
  char root[]=STEAM_TEST_TMP "steam-small-install-XXXXXX",path[1024],exe[512];
  struct steam_backend b={.account=99,.concurrency=2};
  struct steam_install_callbacks cb={.tick=fixture_tick,.progress=fixture_progress};
  const unsigned int concurrency[]={1,2,4,16};unsigned int i,j,error;
  assert(mkdtemp(root));small_manifest(root,40,0);
  for(i=0;i<4;++i){
    b.concurrency=concurrency[i];requests=auth_requests=0;auth_required=1;
    assert(steam_install_run(&b,root,123,&cb)&&result.state==STEAM_DOWNLOAD_COMPLETE&&
      result.batch_files==40&&result.batch_peak_files<=OPEN_FILES&&result.peak_requests==b.concurrency&&
      result.downloaded==40*64&&requests==(int)(40+b.concurrency)&&auth_requests==1);
    assert(steam_install_executable(root,123,exe)&&strstr(exe,"game.exe"));
    for(j=0;j<40;++j){FILE *f;unsigned char saved[64];
      if(j)snprintf(path,sizeof(path),"%s/drive_c/Steam/Fixture_ game/tiny/%03u.dat",root,j);
      else snprintf(path,sizeof(path),"%s/drive_c/Steam/Fixture_ game/game.exe",root);
      f=fopen(path,"rb");assert(f&&fread(saved,1,64,f)==64&&!memcmp(saved,data+(j%2)*64,64)&&!fclose(f));
    }
    assert(!steam_storage_uninstall(root,123,NULL,NULL));
  }
  auth_required=0;requests=0;corrupt_responses=1;
  assert(steam_install_run(&b,root,123,&cb)&&result.integrity_retries==1&&result.downloaded==40*64&&requests>40&&requests<=48);
  assert(!steam_storage_uninstall(root,123,NULL,NULL));requests=0;short_responses=1;
  assert(steam_install_run(&b,root,123,&cb)&&result.integrity_retries==1&&result.downloaded==40*64);
  assert(!steam_storage_uninstall(root,123,NULL,NULL));requests=0;corrupt_forever=1;
  assert(!steam_install_run(&b,root,123,&cb)&&result.error==3103&&result.integrity_retries>=2&&result.integrity_detail==STEAM_INTEGRITY_COMPRESSION&&!steam_install_present(root,123));
  corrupt_forever=0;requests=0;
  assert(steam_install_run(&b,root,123,&cb)&&result.downloaded==40*64&&requests<=40);
  assert(!steam_storage_uninstall(root,123,NULL,NULL));
  auth_required=0;requests=0;cancel_after_first=1;
  assert(!steam_install_run(&b,root,123,&cb)&&result.state==STEAM_DOWNLOAD_CANCELLED&&!steam_install_present(root,123));
  cancel_after_first=0;requests=0;
  assert(steam_install_run(&b,root,123,&cb)&&requests<=40&&result.downloaded==40*64&&steam_install_present(root,123));
  assert(!steam_storage_uninstall(root,123,NULL,NULL));
  /* Lookahead must preserve directory/empty/multi-chunk boundaries and duplicate
   * path order, not discard a manifest entry or let two writers race its file. */
  for(error=1;error<=3;++error){
  small_manifest(root,24,(int)error);requests=0;
  assert(steam_install_run(&b,root,123,&cb)&&result.batch_files==23&&result.downloaded==23*64&&requests==23);
  snprintf(path,sizeof(path),"%s/drive_c/Steam/Fixture_ game/big.dat",root);
  {FILE *f=fopen(path,"rb");unsigned char saved[128];assert(f&&fread(saved,1,128,f)==128&&!memcmp(saved,data,128)&&!fclose(f));}
  snprintf(path,sizeof(path),"%s/drive_c/Steam/Fixture_ game/overlap.dat",root);
  {FILE *f=fopen(path,"rb");unsigned char saved[64];assert(f&&fread(saved,1,64,f)==64&&!memcmp(saved,data+64,64)&&!fclose(f));}
  snprintf(path,sizeof(path),"%s/drive_c/Steam/Fixture_ game/dir/empty.dat",root);
  {struct stat st;assert(!stat(path,&st)&&!st.st_size);}
  assert(!steam_storage_uninstall(root,123,NULL,NULL));
  }
  small_manifest(root,40,0);
  requests=0;cancel_after_first=1;cb.discard_requested=fixture_discard;
  assert(!steam_install_run(&b,root,123,&cb)&&result.state==STEAM_DOWNLOAD_DISCARDED&&!result.cleanup_errno);
  snprintf(path,sizeof(path),"%s/steam/staging/123",root);assert(access(path,F_OK)&&errno==ENOENT);
  snprintf(path,sizeof(path),"%s/steam/manifests/123",root);assert(access(path,F_OK)&&errno==ENOENT);
  cancel_after_first=0;small_manifest(root,40,0);requests=0;
  assert(steam_install_run(&b,root,123,&cb)&&requests==40&&result.batch_files==40);
  assert(!steam_storage_uninstall(root,123,NULL,NULL));assert(!steam_storage_discard(root,123,&error));
  snprintf(path,sizeof(path),"%s/logs/steam-download.log",root);assert(!unlink(path));
  {const char *dirs[]={"logs","steam/staging","steam/manifests","steam/trash","steam/installed","steam","drive_c/Steam","drive_c"};
   for(i=0;i<sizeof(dirs)/sizeof(*dirs);++i){snprintf(path,sizeof(path),"%s/%s",root,dirs[i]);assert(!rmdir(path));}}
  assert(!rmdir(root));puts("40 small-file installs across metadata batches: concurrency 1/2/4/16, shared auth, exact SD bytes, executable registration, interruption/resume and explicit discard passed");
}
static int accept_missing;
static int confirm_fixture(void *ctx,const struct steam_download_view *v) {
  (void)ctx;
  assert(v->imported_depot && v->missing_files==1 && v->total==64);
  return accept_missing;
}
static void repair_tests(void) {
  char root[]=STEAM_TEST_TMP "steam-repair-XXXXXX", folder[1024], marker[1024], dll[1024], exe[1024];
  struct steam_backend b={.account=99,.concurrency=2};
  struct steam_install_callbacks cb={.tick=fixture_tick,.progress=fixture_progress};
  unsigned char saved[64];
  assert(mkdtemp(root));
  small_manifest(root,3,4);
  assert(steam_storage_plan(root,7654,"Fixture",folder) && mkdirs(folder));
  assert(path(marker,sizeof(marker),folder,"autorun-steam-install.ini"));
  assert(path(dll,sizeof(dll),folder,UE_THIRD "Vorbis/Win64/VS2015/libvorbisfile_64.dll"));
  assert(path(exe,sizeof(exe),folder,"game.exe"));
  assert(steam_storage_record(root,7654,folder));
  /* Only the two installed depots are eligible. A different owner or
   * one stale manifest must prevent any partial repair. */
  {
    struct steam_app catalog = {.count=3, .depots={
      {.id=22,.manifest=33}, {.id=44,.manifest=55}, {.id=66,.manifest=77}}};
    FILE *f=fopen(marker,"w");
    assert(f && fputs("autorun_steam_install=1\nappid=7654\ndepot.66=77\ndepot.44=55\n",f)>=0 && !fclose(f));
    assert(!repair_depots(folder,&catalog,123));
    catalog.depots[1].manifest++;
    assert(!repair_depots(folder,&catalog,7654));
    catalog.depots[1].manifest--;
    assert(repair_depots(folder,&catalog,7654));
    assert(catalog.count==2 && catalog.depots[0].id==44 && catalog.depots[1].id==66);
  }
  requests=auth_required=0;
  for(unsigned rev=998;rev<=999;rev++) {
    FILE *f=fopen(marker,"w");
    assert(f && fprintf(f,"autorun_steam_install=1\nappid=7654\ndepot.9876=%u\n",rev)>0 && !fclose(f));
    if(rev==998) {
      assert(!steam_install_repair_libraries(&b,root,7654,&cb,7));
      assert(!requests && access(dll,F_OK));
    }
  }
  assert(steam_install_repair_libraries(&b,root,7654,&cb,7));
  assert(requests==1 && result.total==64 && access(exe,F_OK));
  FILE *f=fopen(dll,"rb");
  assert(f && fread(saved,1,64,f)==64 && !memcmp(saved,data+64,64) && !fclose(f));
  f=fopen(dll,"wb");
  assert(f && fputs("keep",f)>=0 && !fclose(f));
  assert(steam_install_repair_libraries(&b,root,7654,&cb,7));
  f=fopen(dll,"rb");
  assert(f && fread(saved,1,64,f)==4 && !memcmp(saved,"keep",4) && !fclose(f));
  assert(requests==1 && !result.total);
  /* An imported copy lacks depot pins. Compare the selected executable,
   * require confirmation and keep all existing files intact. */
  f=fopen(marker,"w");
  assert(f && fputs("autorun_steam_install=1\nappid=7654\nexecutable=game.exe\n",f)>=0 && !fclose(f));
  f=fopen(exe,"wb");
  assert(f && fwrite(data+64,1,64,f)==64 && !fclose(f));
  cb.confirm_missing=confirm_fixture;
  assert(!steam_install_repair_libraries(&b,root,7654,&cb,STEAM_CHECK_MISSING));
  assert(result.error==STEAM_BUILD_MISMATCH && requests==1);
  f=fopen(exe,"wb");
  assert(f && fwrite(data,1,64,f)==64 && !fclose(f));
  assert(!steam_install_repair_libraries(&b,root,7654,&cb,STEAM_CHECK_MISSING));
  assert(result.state==STEAM_DOWNLOAD_CANCELLED && requests==1);
  accept_missing=1;
  assert(steam_install_repair_libraries(&b,root,7654,&cb,STEAM_CHECK_MISSING));
  assert(requests==2 && result.missing_files==1);
  f=fopen(dll,"rb");
  assert(f && fread(saved,1,64,f)==4 && !memcmp(saved,"keep",4) && !fclose(f));
  char restored[1024];
  assert(path(restored,sizeof(restored),folder,"tiny/002.dat"));
  f=fopen(restored,"rb");
  assert(f && fread(saved,1,64,f)==64 && !memcmp(saved,data,64) && !fclose(f));
  assert(steam_install_repair_libraries(&b,root,7654,&cb,STEAM_CHECK_MISSING));
  assert(requests==2 && !result.missing_files && !steam_storage_uninstall(root,7654,NULL,NULL));
  puts("Steam missing-file check passed: mismatch, cancellation, restore, preservation and rescan");
}

static int update_accept, update_prompts;
static uint64_t expected_download;
static int update_prompt(void *ctx,const struct steam_download_view *v) {
  (void)ctx;
  ++update_prompts;
  assert(v->update_bytes==expected_download);
  return update_accept;
}
static void update_put(const char *name,const void *bytes,size_t size) {
  FILE *fp=fopen(name,"wb");
  assert(fp && fwrite(bytes,1,size,fp)==size && !fclose(fp));
}
static void update_check(const char *name,const void *bytes,size_t size) {
  unsigned char saved[128];
  FILE *fp=fopen(name,"rb");
  assert(fp && fread(saved,1,sizeof(saved),fp)==size && !memcmp(saved,bytes,size) && !fclose(fp));
}
static int dll_prompt(void *ctx,const struct steam_download_view *v) {
  (void)ctx;
  assert(v->libraries_only && v->different_build && v->missing_files==2 && v->total==128);
  return accept_missing;
}
static void imported_dll_tests(void) {
  char root[]=STEAM_TEST_TMP "steam-dll-XXXXXX",folder[512],marker[1024],exe[1024],other[1024];
  struct steam_backend b={.account=99,.concurrency=2};
  struct steam_install_callbacks cb={.tick=fixture_tick,.progress=fixture_progress,.confirm_missing=dll_prompt};
  const char *imported="autorun_steam_install=1\nappid=123\naccount=99\nlanguage=english\nexecutable=game.exe\n";
  assert(mkdtemp(root));
  small_manifest(root,4,5);
  assert(steam_storage_plan(root,123,"Fixture",folder) && mkdirs(folder));
  assert(steam_storage_record(root,123,folder));
  assert(path(marker,sizeof(marker),folder,UPDATE_MARKER) && path(exe,sizeof(exe),folder,"game.exe"));
  update_put(marker,imported,strlen(imported));
  update_put(exe,data+64,64);
  int tbb=ue_library_index(UE_THIRD "Intel/TBB/Win64/tbb.dll");
  int oidn=ue_library_index(UE_THIRD "Intel/OpenImageDenoise/Win64/OpenImageDenoise.dll");
  assert(tbb>=0 && oidn>=0 && tbb!=oidn);
  unsigned mask=(1u<<tbb)|(1u<<oidn);
  requests=auth_required=accept_missing=0;
  assert(!steam_install_repair_libraries(&b,root,123,&cb,mask));
  assert(!requests && result.state==STEAM_DOWNLOAD_CANCELLED && !ue_library_present(folder,tbb));
  accept_missing=1;
  assert(steam_install_repair_libraries(&b,root,123,&cb,mask));
  assert(requests==2 && ue_library_present(folder,tbb) && ue_library_present(folder,oidn));
  update_check(exe,data+64,64);
  update_check(marker,imported,strlen(imported));
  assert(path(other,sizeof(other),folder,"tiny/003.dat") && access(other,F_OK));
  assert(!steam_storage_uninstall(root,123,NULL,NULL));
  puts("Imported DLLs passed: build warning, decline, only two requested DLLs, lookup and preservation");
}
static void update_tests(void) {
  char root[]=STEAM_TEST_TMP "steam-update-XXXXXX",folder[512],marker[1024],exe[1024],big[1024],local[1024];
  struct steam_backend b={.account=99,.concurrency=2};
  struct steam_install_callbacks cb={.tick=fixture_tick,.progress=fixture_progress,.confirm_missing=update_prompt};
  const char *imported="autorun_steam_install=1\nappid=123\naccount=99\nlanguage=english\nexecutable=game.exe\n";
  assert(mkdtemp(root));
  small_manifest(root,10,1);
  requests=auth_required=0;
  assert(steam_install_run(&b,root,123,&cb));
  assert(steam_storage_directory(root,123,folder));
  assert(path(marker,sizeof(marker),folder,UPDATE_MARKER) && path(exe,sizeof(exe),folder,"game.exe"));
  assert(path(big,sizeof(big),folder,"big.dat") && path(local,sizeof(local),folder,"game.wine-nx.txt"));
  update_put(local,"custom",6);
  update_put(marker,imported,strlen(imported));
  update_put(exe,data+64,64);
  update_put(big,data,64);
  struct stat before,after;
  assert(!stat(big,&before));
  requests=0;
  expected_download=encrypted_size[0]+encrypted_size[1];
  low_disk=1;
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(result.error==INSTALL_DISK && !result.cached_files && result.report_saved);
  assert(!requests && !update_prompts && !steam_update_blocked(root,exe));
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(result.error==INSTALL_DISK && result.cached_files==8 && result.report_saved);
  /* Same-length edits invalidate the affected record, even on coarse clocks. */
  update_put(exe,"different",9);
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(result.cached_files==7 && result.error==INSTALL_DISK);
  update_put(exe,"otherdata",9);
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(result.cached_files==7 && result.error==INSTALL_DISK);
  update_put(exe,data+64,64);
  char report_path[1024];
  assert(path(report_path,sizeof(report_path),root,"steam/manifests/123/update-scan-v1.bin"));
  /* Damage the local digest of a single record, preserving the key and
   * length. Its checksum should prevent a hit without losing later rows. */
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  FILE *damaged=fopen(report_path,"r+b");
  assert(damaged && !fseek(damaged,20,SEEK_SET));
  int value=fgetc(damaged);
  assert(value!=EOF && !fseek(damaged,20,SEEK_SET) && fputc(value^1,damaged)!=EOF && !fclose(damaged));
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(result.cached_files==7 && result.error==INSTALL_DISK && !requests);
  update_put(report_path,"truncated",9);
  low_disk=0;
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(!requests && update_prompts==1 && result.state==STEAM_DOWNLOAD_CANCELLED);
  assert(!steam_update_blocked(root,exe));
  assert(result.patch_files==1 && result.stage_bytes==64 && result.report_saved && !result.cached_files);
  update_accept=cancel_at_commit=1;
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(requests==2 && result.state==STEAM_DOWNLOAD_CANCELLED);
  assert(steam_update_blocked(root,exe));
  assert(!stat(big,&after) && before.st_ino==after.st_ino);
  assert(result.completed_files==2 && result.update_pending && result.cached_files==8);
  assert(access(report_path,F_OK));
  puts("Saved scan passed: low disk, two retries, selective invalidation, damaged report and fresh space check");
  update_check(exe,data,64);
  update_check(big,data,128);
  update_check(marker,imported,strlen(imported));
  cancel_at_commit=explicit_discard=0;
  expected_download=0;
  assert(steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  update_check(big,data,128);
  update_check(exe,data,64);
  update_check(local,"custom",6);
  assert(missing_has_pins(folder)==1 && !steam_update_blocked(root,exe));
  assert(steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(requests==2 && update_prompts==3);
  char stale[256],overlap[1024];
  snprintf(stale,sizeof(stale),"%sdepot.124=998\n",imported);
  update_put(marker,stale,strlen(stale));
  unsigned char swapped[128];
  memcpy(swapped,data+64,64); memcpy(swapped+64,data,64);
  update_put(big,swapped,128);
  small_manifest(root,12,1);
  expected_download=encrypted_size[1];
  assert(steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(requests==3 && update_prompts==4);
  update_check(big,data,128);
  assert(path(overlap,sizeof(overlap),folder,"overlap.dat"));
  update_check(overlap,data+64,64);
  char stage[1024],old[1024],journal[1024],tmp[1024];
  assert(update_paths(root,123,stage,old) && mkdirs(old) && mkdirs(stage));
  assert(path(journal,sizeof(journal),root,UPDATE_PENDING));
  const char *rows="update1 123 2\n1\tbig.dat\tbig.dat\n1\t" UPDATE_MARKER "\t" UPDATE_MARKER "\n";
  update_put(journal,rows,strlen(rows));
  assert(path(tmp,sizeof(tmp),old,"0") && !rename(big,tmp));
  update_put(big,"new",3);
  assert(path(tmp,sizeof(tmp),old,"1") && !rename(marker,tmp));
  assert(path(tmp,sizeof(tmp),stage,UPDATE_MARKER));
  update_put(tmp,"new",3);
  assert(steam_update_recover(root) && steam_update_recover(root));
  update_check(big,data,128);
  assert(missing_has_pins(folder)==1 && path(tmp,sizeof(tmp),stage,"big.dat"));
  update_check(tmp,"new",3);
  /* Crash after backing up one staged file, before promoting it. */
  const char *row="file1 123 1\n1\tbig.dat\tbig.dat\n";
  update_put(journal,row,strlen(row));
  assert(path(tmp,sizeof(tmp),old,"0") && !rename(big,tmp));
  assert(steam_update_recover(root) && steam_update_recover(root));
  update_check(big,data,128);
  assert(path(tmp,sizeof(tmp),stage,"big.dat") && !unlink(tmp));
  /* A partially written live file and still-current pins must force a real
   * scan. Reuse the valid first chunk and download only the torn second. */
  char lock[1024];
  assert(path(lock,sizeof(lock),folder,STEAM_UPDATE_LOCK) && update_begin(lock,123));
  unsigned char torn[128];
  memcpy(torn,data,128);
  memset(torn+92,0,36);
  update_put(big,torn,128);
  assert(!stat(big,&before) && steam_update_blocked(root,exe));
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_CHECK_MISSING));
  assert(result.error==STEAM_UPDATE_INCOMPLETE);
  expected_download=encrypted_size[1];
  corrupt_forever=1;
  assert(!steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  corrupt_forever=0;
  assert(result.error==INSTALL_CORRUPT && result.patch_files==1 && !result.stage_bytes);
  update_check(big,torn,128);
  assert(steam_update_blocked(root,exe));
  requests=0;
  assert(steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(requests==1 && !steam_update_blocked(root,exe) && !stat(big,&after));
  assert(before.st_ino==after.st_ino && !result.stage_bytes && result.completed_files==1);
  update_check(big,data,128);
  /* A shorter target with a matching prefix only needs a truncate. */
  FILE *extended=fopen(big,"ab");
  assert(extended && fputs("extra",extended)>=0 && !fclose(extended));
  assert(update_begin(lock,123));
  expected_download=0;
  assert(steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(requests==1 && result.patch_files==1 && !result.stage_bytes);
  update_check(big,data,128);
  /* A later shrink pays for an earlier missing file. The two records
   * must run out of manifest order, with no up-front allocation. */
  extended=fopen(big,"ab");
  assert(extended && fwrite(data,1,128,extended)==128 && !fclose(extended));
  assert(path(tmp,sizeof(tmp),folder,"tiny/001.dat") && !unlink(tmp));
  assert(update_begin(lock,123));
  expected_download=encrypted_size[1];
  assert(steam_install_repair_libraries(&b,root,123,&cb,STEAM_UPDATE_GAME));
  assert(!result.stage_bytes && requests==2 && result.completed_files==2);
  update_check(big,data,128);
  update_check(tmp,data+64,64);
  puts("Peak space passed: release space before allocating earlier manifest entry");
  assert(!steam_storage_uninstall(root,123,NULL,NULL));
  puts("In-place patch passed: no temporary copy, file identity, torn chunk, corrupt CDN, resume and shrink");
  puts("Steam updates passed: imports, decline, cancellation, resume, depot pins, reordered chunks, overlaps and rollback");
}

int main(void) {
  char root[] = STEAM_TEST_TMP "steam-parallel-install-XXXXXX", stage[1024], final[1024],
       name[1152];
  FILE *f;
  struct steam_backend b = {.account = 99, .concurrency = 2};
  struct steam_install_callbacks cb = {.tick = fixture_tick,
                                       .progress = fixture_progress};
  unsigned char readback[128];
  unsigned int i;
  repair_tests();
  imported_dll_tests();
  update_tests();
  requests=0;
  assert(!serial_fixture_main());
  small_installer_tests();
  assert(mkdtemp(root));
  fixtures(root);
  requests = auth_requests = 0;
  auth_required = 1;
  assert(steam_install_run(&b, root, 123, &cb) && result.peak_requests == 2 &&
         requests == 4 && auth_requests == 1);
  assert(steam_install_executable(root, 123, name));
  f = fopen(name, "rb");
  assert(f && fread(readback, 1, 128, f) == 128 &&
         !memcmp(readback, data, 128));
  fclose(f);
  snprintf(final, sizeof(final), "%s/drive_c/Steam/Fixture_ game", root);
  snprintf(stage, sizeof(stage), "%s/steam/staging/123", root);
  assert(!rename(final, stage));
  snprintf(name, sizeof(name), "%s/autorun-steam-install.ini", stage);
  assert(!unlink(name));
  snprintf(name, sizeof(name), "%s/game.exe", stage);
  f = fopen(name, "r+b");
  assert(f && fputc(255, f) != EOF && !fseek(f, 64, SEEK_SET) &&
         fputc(255, f) != EOF && !fclose(f));
  requests = 0;
  auth_required = 0;
  cancel_after_first = 1;
  assert(!steam_install_run(&b, root, 123, &cb) &&
         result.state == STEAM_DOWNLOAD_CANCELLED &&
         !steam_install_present(root, 123));
  assert(result.downloaded <= 128);
  cancel_after_first = 0;
  requests = 0;
  assert(steam_install_run(&b, root, 123, &cb) && requests <= 2 &&
         steam_install_present(root, 123));
  assert(!steam_storage_uninstall(root,123,NULL,NULL));
  requests=0;cancel_after_first=1;explicit_discard=0;cb.discard_requested=fixture_discard;
  assert(!steam_install_run(&b,root,123,&cb)&&result.state==STEAM_DOWNLOAD_DISCARDED&&!result.cleanup_errno);
  snprintf(name,sizeof(name),"%s/steam/staging/123",root);assert(access(name,F_OK)&&errno==ENOENT);
  snprintf(name,sizeof(name),"%s/steam/manifests/123",root);assert(access(name,F_OK)&&errno==ENOENT);
  fixtures(root);requests=0;cancel_after_first=explicit_discard=0;
  assert(steam_install_run(&b,root,123,&cb)&&requests==2&&steam_install_present(root,123));
  assert(!steam_storage_uninstall(root, 123, NULL, NULL));
  {
    const char *files[] = {"logs/steam-download.log", "steam/staging/123.plan",
                           "steam/manifests/123/124-999.zip",
                           "steam/manifests/123/124-999.manifest"};
    for (i = 0; i < sizeof(files) / sizeof(*files); ++i) {
      snprintf(name, sizeof(name), "%s/%s", root, files[i]);
      unlink(name);
    }
  }
  {
    const char *dirs[] = {"logs",
                          "steam/staging",
                          "steam/manifests/123",
                          "steam/manifests",
                          "steam/trash",
                          "steam/installed",
                          "steam",
                          "drive_c/Steam",
                          "drive_c"};
    for (i = 0; i < sizeof(dirs) / sizeof(*dirs); ++i) {
      snprintf(name, sizeof(name), "%s/%s", root, dirs[i]);
      rmdir(name);
    }
  }
  assert(!rmdir(root));
  puts("Parallel installer: out-of-order verified writes, shared CDN "
       "authorization, cancellation and reverified resume passed");
  return 0;
}
