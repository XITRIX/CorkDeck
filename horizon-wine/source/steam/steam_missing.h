/* Included by steam_install.c. Only absent files in an authenticated, matching
 * manifest are candidates. Keep the plan in manifest order for the second pass. */
struct missing_entry { char *path; uint64_t size; size_t depot;
  char *destination;
  uint64_t *offsets;
  size_t chunks;
  unsigned char sha[20];
  uint64_t previous_size, manifest_position, required, released;
  int in_place, mirror; };
struct missing_plan {
  struct missing_entry *files;
  size_t count, capacity, cursor;
};

static void missing_free(struct missing_plan *p) {
  for (size_t i=0;i<p->count;i++) {
    free(p->files[i].path);
    free(p->files[i].destination);
    free(p->files[i].offsets);
  }
  free(p->files);
}

static int missing_add(struct missing_plan *p, size_t depot,
                       const struct steam_manifest_file *mapping) {
  if (p->count==p->capacity) {
    size_t n=p->capacity ? 2*p->capacity : 64;
    if (n>262144) return 0;
    void *files=realloc(p->files,n*sizeof(*p->files));
    if (!files) return 0;
    p->files=files;
    p->capacity=n;
  }
  char *name=strdup(mapping->path);
  if (!name) return 0;
  p->files[p->count]=(struct missing_entry){.path=name,.size=mapping->size,.depot=depot};
  memcpy(p->files[p->count++].sha,mapping->sha,20);
  return 1;
}

static int missing_match(struct missing_plan *p,size_t depot,const char *name) {
  if (p->cursor>=p->count || p->files[p->cursor].depot!=depot ||
      strcmp(p->files[p->cursor].path,name)) return 0;
  p->cursor++;
  return 1;
}

/* The executable must match Steam byte for byte. An imported installation
 * without depot IDs can only establish the version of the executable's depot. */
static unsigned hash_installed_file(const char *exe, unsigned char digest[20],
                                   const struct steam_install_callbacks *cb,
                                   struct steam_download_view *view) {
  uint64_t last=millis();
  struct stat st;
  if (lstat(exe,&st) || !S_ISREG(st.st_mode) || st.st_size<=0) return INSTALL_IO;
  FILE *fp=fopen(exe,"rb");
  if (!fp) return INSTALL_IO;
  unsigned char *buf=malloc(256*1024);
  if (!buf) { fclose(fp); return 5; }
  struct steam_sha1 hash;
  steam_sha1_begin(&hash);
  unsigned error=0;
  size_t n;
  while ((n=fread(buf,1,256*1024,fp))) {
    steam_sha1_update(&hash,buf,n);
    if (view) {
      view->downloaded+=n;
      if (millis()-last>=250) { last=millis(); progress(cb,view); }
    }
    if (!tick(cb)) { error=INSTALL_CANCELLED; break; }
  }
  if (ferror(fp)) error=INSTALL_IO;
  steam_sha1_end(&hash,digest);
  fclose(fp);
  free(buf);
  return error;
}

static unsigned missing_executable(const char *exe, unsigned char digest[20],
                                   const struct steam_install_callbacks *cb) {
  return hash_installed_file(exe,digest,cb,NULL);
}

static int missing_has_pins(const char *folder) {
  char name[1024], line[512];
  if (!path(name,sizeof(name),folder,"autorun-steam-install.ini")) return -1;
  FILE *f=fopen(name,"r");
  if (!f) return -1;
  int pinned=0;
  while (fgets(line,sizeof(line),f))
    if (!strncmp(line,"depot.",6)) pinned=1;
  if (ferror(f)) pinned=-1;
  fclose(f);
  return pinned;
}

static int missing_publish(const struct missing_plan *plan,const char *stage,const char *final) {
  for (size_t i=0;i<plan->count;i++) {
    char src[1024], dst[1024];
    struct stat st;
    const struct missing_entry *e=&plan->files[i];
    if (!path(src,sizeof(src),stage,e->path) || !path(dst,sizeof(dst),final,e->path) ||
        !parents(dst) || lstat(src,&st) || !S_ISREG(st.st_mode) ||
        (uint64_t)st.st_size!=e->size || !lstat(dst,&st) || errno!=ENOENT ||
        rename(src,dst)) return 0;
  }
  return 1;
}
