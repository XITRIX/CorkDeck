/* Included by steam_install.c. Update staging is separate from fresh installs
 * and missing-file repairs. An interrupted update must finish before launch. */
#define UPDATE_MARKER "autorun-steam-install.ini"
#define UPDATE_PENDING "steam/update.pending"
#define UPDATE_DONE "steam/update.committed"

static int update_kind(const char *name) {
  struct stat st;
  if (lstat(name, &st))
    return errno == ENOENT ? 0 : -1;
  return S_ISREG(st.st_mode) ? 1 : -1;
}

/* Keep the original depot pins until every file is durable. Presence of
 * this sentinel requires a full rescan even when Steam rolls a version back.
 * The file data itself is the checkpoint: only verified chunks are reused. */
int steam_update_blocked(const char *root, const char *target) {
  char prefix[768], lock[1024];
  if (!path(prefix, sizeof(prefix), root, "drive_c/Steam/"))
    return 1;
  size_t n = strlen(prefix);
  if (!target || strncasecmp(prefix, target, n))
    return 0;
  const char *slash = strchr(target + n, '/');
  if (!slash)
    return 0;
  if (snprintf(lock, sizeof(lock), "%.*s/" STEAM_UPDATE_LOCK,
               (int)(slash - target), target) >= (int)sizeof(lock))
    return 1;
  return update_kind(lock) != 0;
}

static int update_begin(const char *lock, uint32_t id) {
  int exists = update_kind(lock);
  if (exists)
    return exists == 1;
  FILE *fp = fopen(lock, "wb");
  if (!fp)
    return 0;
  int ok =
      fprintf(fp, "resume1 %u\n", id) > 0 && !fflush(fp) && !fsync(fileno(fp));
  return !fclose(fp) && ok;
}

static int update_paths(const char *root, uint32_t id, char *stage, char *old) {
  int n = snprintf(stage, 1024, "%s/steam/updates/%u/new", root, id);
  int m = snprintf(old, 1024, "%s/steam/updates/%u/old", root, id);
  return id && n > 0 && n < 1024 && m > 0 && m < 1024;
}

static int update_protected(const char *name) {
  const char *leaf = strrchr(name, '/');
  leaf = leaf ? leaf + 1 : name;
  const char *ext = strrchr(leaf, '.');
  if (!strcasecmp(leaf, STEAM_UPDATE_LOCK) ||
      !strcasecmp(leaf, UPDATE_MARKER) ||
      !strcasecmp(leaf, STEAM_ENGINE_JOURNAL) ||
      !strcasecmp(leaf, "autorun-steam.ini") ||
      !strcasecmp(leaf, "steam_appid.txt") || !strcasecmp(leaf, "dxvk.conf") ||
      !strncasecmp(name, "autorun-steam-local/", 20) ||
      (ext &&
       (!strcasecmp(ext, ".sav") || !strcasecmp(ext, ".autorun-original"))))
    return 1;
  const char *suffix[] = {".wine-nx.txt", ".args.txt", ".box64.txt",
                          ".keys.txt"};
  for (size_t i = 0; i < sizeof(suffix) / sizeof(*suffix); i++)
    if (strlen(leaf) >= strlen(suffix[i]) &&
        !strcasecmp(leaf + strlen(leaf) - strlen(suffix[i]), suffix[i]))
      return 1;
  for (const char *p = name; p; p = strchr(p, '/')) {
    if (*p == '/')
      p++;
    if (!strncasecmp(p, "Saved/", 6) || !strncasecmp(p, "Saves/", 6) ||
        !strncasecmp(p, "SaveGames/", 10))
      return 1;
  }
  return 0;
}

/* When the local adapter is active the depot's data belongs in its original
 * SDK backup. If the stock SDK was restored, update both identical copies. */
static int update_destination(const char *final, const char *name,
                              char out[384], int *mirror) {
  char file[1024], backup[1024];
  const char *leaf = strrchr(name, '/');
  leaf = leaf ? leaf + 1 : name;
  *mirror = 0;
  strcpy(out, name);
  if (strcasecmp(leaf, "steam_api.dll") && strcasecmp(leaf, "steam_api64.dll"))
    return 1;
  if (snprintf(out, 384, "%s.autorun-original", name) >= 384 ||
      !path(backup, sizeof(backup), final, out) ||
      !path(file, sizeof(file), final, name))
    return 0;
  int k = update_kind(backup);
  if (k < 0)
    return 0;
  if (!k) {
    strcpy(out, name);
    return 1;
  }
  if (update_kind(file) != 1)
    return 1;
  unsigned char a[20], b[20];
  const struct steam_install_callbacks empty = {0};
  if (missing_executable(file, a, &empty) ||
      missing_executable(backup, b, &empty))
    return 0;
  *mirror = !memcmp(a, b, 20);
  return 1;
}

/* Last depot wins for overlapping Steam paths, as in the fresh installer. */
struct update_owner {
  char *name;
  size_t depot, remaining;
};
struct update_index {
  struct update_owner *table;
  size_t capacity, count;
};
static size_t update_slot(struct update_index *index, const char *name) {
  unsigned hash = 5381;
  for (const unsigned char *p = (const unsigned char *)name; *p; p++)
    hash = hash * 33 + (*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
  size_t slot = hash & (index->capacity - 1);
  while (index->table[slot].name && strcasecmp(index->table[slot].name, name))
    slot = (slot + 1) & (index->capacity - 1);
  return slot;
}
static int update_index_add(struct update_index *index, const char *name,
                            size_t depot) {
  if (index->count * 2 >= index->capacity) {
    size_t n = index->capacity ? index->capacity * 2 : 256;
    struct update_owner *old = index->table, *table = calloc(n, sizeof(*table));
    if (!table)
      return 0;
    index->table = table;
    size_t previous = index->capacity;
    index->capacity = n;
    for (size_t i = 0; i < previous; i++)
      if (old[i].name)
        table[update_slot(index, old[i].name)] = old[i];
    free(old);
  }
  struct update_owner *entry = index->table + update_slot(index, name);
  if (!entry->name) {
    if (!(entry->name = strdup(name)))
      return 0;
    index->count++;
  }
  entry->remaining++;
  entry->depot = depot;
  return 1;
}
static void update_index_free(struct update_index *index) {
  for (size_t i = 0; i < index->capacity; i++)
    free(index->table[i].name);
  free(index->table);
}

/* Index the local chunks by digest so a reordered chunk can also be reused. */
struct update_chunk {
  unsigned char sha[20];
  uint32_t size;
  uint64_t offset;
};
static int update_compare(const void *a, const void *b) {
  const struct update_chunk *x = a, *y = b;
  int cmp = memcmp(x->sha, y->sha, 20);
  return cmp ? cmp : (x->size > y->size) - (x->size < y->size);
}

/* Within each depot release space first. For net growth, pay the largest
 * temporary overlap first, before permanent allocations accumulate. */
static int update_order(const void *x, const void *y) {
  const struct missing_entry *a = x, *b = y;
  if (a->depot != b->depot)
    return a->depot < b->depot ? -1 : 1;
  int shrink = a->released > a->required;
  if (shrink != (b->released > b->required))
    return shrink ? -1 : 1;
  if (shrink && a->required != b->required)
    return a->required < b->required ? -1 : 1;
  if (!shrink && a->released != b->released)
    return a->released > b->released ? -1 : 1;
  return (a->manifest_position > b->manifest_position) -
         (a->manifest_position < b->manifest_position);
}
static int update_peak(struct missing_plan *plan, uint64_t *needed) {
  uint64_t allocated = 0, released = 0;
  *needed = 0;
  if (plan->count > 1)
    qsort(plan->files, plan->count, sizeof(*plan->files), update_order);
  for (size_t i = 0; i < plan->count; i++) {
    const struct missing_entry *e = &plan->files[i];
    if (e->required > UINT64_MAX - allocated ||
        e->released > UINT64_MAX - released)
      return 0;
    allocated += e->required;
    if (allocated > released && allocated - released > *needed)
      *needed = allocated - released;
    released += e->released;
  }
  return 1;
}

#include "steam_scan_report.h"

static unsigned update_scan(struct scan_report *report, uint64_t version,
                            struct steam_manifest_file *mapping, size_t depot,
                            const char *final, const char *stage,
                            struct missing_plan *plan,
                            struct steam_download_view *v,
                            const struct steam_install_callbacks *cb,
                            unsigned char *buf, uint64_t *last) {
  char destination[384], file[1024], temp[1024];
  int mirror = 0;
  if (!update_destination(final, mapping->path, destination, &mirror) ||
      !path(file, sizeof(file), final, destination) ||
      !path(temp, sizeof(temp), stage, mapping->path))
    return INSTALL_PATH;
  struct stat st;
  int present = update_kind(file), staged = update_kind(temp);
  if (present < 0 || staged < 0 || (present && lstat(file, &st)))
    return INSTALL_IO;
  uint64_t length = present ? (uint64_t)st.st_size : 0;
  struct steam_chunk *chunks = NULL;
  size_t count = 0, local_count = 0;
  if (!ordered_chunks(mapping, &chunks, &count))
    return INSTALL_CORRUPT;
  struct update_chunk *local = calloc(count + 1, sizeof(*local));
  uint64_t *offsets = malloc((count + 1) * sizeof(*offsets));
  FILE *in = present ? fopen(file, "rb") : NULL;
  FILE *partial = staged ? fopen(temp, "rb") : NULL;
  unsigned error = 0;
  unsigned char *record = NULL;
  size_t bytes = count * 20 + 20;
  int hit = 0;
  const char *ext = strrchr(mapping->path, '.');
  int inplace = present && !staged && !mirror &&
                !strcmp(mapping->path, destination) &&
                (!ext || (strcasecmp(ext, ".exe") && strcasecmp(ext, ".dll")));
  int changed = !present || length != mapping->size;
  /* A crash can happen after the last write but before readback. On
   * recovery also check the whole digest of apparently completed files. */
  int recheck = v->update_pending && !changed && count;
  struct steam_sha1 whole;
  unsigned char digest[20];
  if (recheck)
    steam_sha1_begin(&whole);
  if (!local || !offsets || (present && !in) || (staged && !partial)) {
    error = INSTALL_IO;
    goto done;
  }
  if (count && (report->in || report->out)) {
    unsigned char key[20] = {0}, sum[20];
    record = calloc(1, bytes + 20);
    if (!record)
      report_close(report, 0);
    else {
      int usable = in && report_key(key, file, in, &st, version, mapping,
                                    chunks, count, buf);
      if (in && !usable && fseek(in, 0, SEEK_SET)) {
        error = INSTALL_IO;
        goto done;
      }
      if (report->in &&
          fread(record, 1, bytes + 20, report->in) == bytes + 20 && usable &&
          !memcmp(record, key, 20)) {
        steam_sha1(record, bytes, sum);
        hit = !memcmp(sum, record + bytes, 20);
      }
      if (!hit) {
        memset(record, 0, bytes);
        memcpy(record, key, 20);
      } else {
        ++v->cached_files;
        v->cached_bytes += length < mapping->size ? length : mapping->size;
      }
    }
  }
  snprintf(v->file, sizeof(v->file), "%.127s", mapping->path);
  for (size_t j = 0; j < count; j++) {
    const struct steam_chunk *c = chunks + j;
    if (!c->original || c->original > STEAM_CHUNK_LIMIT ||
        c->offset > LONG_MAX) {
      error = INSTALL_CORRUPT;
      goto done;
    }
    if (!tick(cb)) {
      error = INSTALL_CANCELLED;
      goto done;
    }
    offsets[j] = UINT64_MAX;
    if (in && c->offset + c->original <= length) {
      if (!hit && fread(buf, 1, c->original, in) != c->original) {
        error = INSTALL_IO;
        goto done;
      }
      struct update_chunk *item = &local[local_count++];
      item->size = c->original;
      item->offset = c->offset;
      if (hit)
        memcpy(item->sha, record + 20 + j * 20, 20);
      else {
        steam_sha1(buf, c->original, item->sha);
        if (record)
          memcpy(record + 20 + j * 20, item->sha, 20);
      }
      if (recheck)
        steam_sha1_update(&whole, buf, c->original);
      if (memcmp(item->sha, c->sha, 20))
        changed = 1;
      else
        offsets[j] = c->offset;
    }
    v->scan_bytes += c->original;
    if (millis() - *last >= 250) {
      *last = millis();
      progress(cb, v);
    }
  }
  if (record && report->out) {
    steam_sha1(record, bytes, record + bytes);
    if (fwrite(record, 1, bytes + 20, report->out) != bytes + 20)
      report_close(report, 0);
  }
  if (!changed)
    goto done;
  qsort(local, local_count, sizeof(*local), update_compare);
  for (size_t j = 0; j < count; j++) {
    /* Prefer a matching chunk already in place over another identical
     * chunk at a different offset (common for zero-filled archive ranges). */
    if (offsets[j] != UINT64_MAX)
      continue;
    struct update_chunk key = {.size = chunks[j].original};
    memcpy(key.sha, chunks[j].sha, 20);
    const struct update_chunk *found =
        bsearch(&key, local, local_count, sizeof(*local), update_compare);
    /* A moved source could be overwritten by an earlier asynchronous
     * write. Rebuild just this file separately when offsets depend on it. */
    if (found)
      inplace = 0;
    offsets[j] = found ? found->offset : UINT64_MAX;
    if (partial && valid_chunk(partial, chunks + j, buf))
      offsets[j] = UINT64_MAX;
    else if (!found)
      v->update_bytes += chunks[j].compressed;
    if (partial && !tick(cb)) {
      error = INSTALL_CANCELLED;
      goto done;
    }
  }
  if (!missing_add(plan, depot, mapping)) {
    error = 5;
    goto done;
  }
  struct missing_entry *entry = &plan->files[plan->count - 1];
  entry->offsets = offsets;
  offsets = NULL;
  entry->chunks = count;
  entry->mirror = mirror;
  entry->previous_size = length;
  entry->in_place = inplace;
  if (!(entry->destination = strdup(destination))) {
    error = 5;
    goto done;
  }
  v->missing_files = (unsigned)plan->count;
done:
  if (recheck) {
    steam_sha1_end(&whole, digest);
    if (!error && !changed && memcmp(digest, mapping->sha, 20))
      error = INSTALL_CORRUPT;
  }
  if (in)
    fclose(in);
  if (partial)
    fclose(partial);
  free(record);
  free(offsets);
  free(local);
  free(chunks);
  return error;
}

/* A published journal describes every rename before the first live file
 * changes. A pending journal rolls back, a committed journal only cleans up. */
static int update_pair(const char *src, const char *dst, int marker) {
  if (marker)
    return !strcmp(src, UPDATE_MARKER) && !strcmp(dst, UPDATE_MARKER);
  if (!strcmp(src, dst))
    return !update_protected(src);
  const char *name = strlen(src) < strlen(dst) ? src : dst;
  const char *other = name == src ? dst : src;
  const char *leaf = strrchr(name, '/');
  leaf = leaf ? leaf + 1 : name;
  return !update_protected(name) &&
         (!strcasecmp(leaf, "steam_api.dll") ||
          !strcasecmp(leaf, "steam_api64.dll")) &&
         !strncmp(name, other, strlen(name)) &&
         !strcmp(other + strlen(name), ".autorun-original");
}

enum update_action { UPDATE_APPLY, UPDATE_ROLLBACK, UPDATE_CLEAN };
static int update_replay(const char *root, const char *journal,
                         enum update_action action) {
  char line[900], base[512], stage[1024], old[1024], src[1024], dst[1024],
      backup[1024];
  unsigned id = 0;
  size_t count = 0;
  FILE *fp = fopen(journal, "rb");
  if (!fp)
    return 0;
  int single = 0;
  int ok = fgets(line, sizeof(line), fp) &&
           (sscanf(line, "update1 %u %zu", &id, &count) == 2 ||
            (single = sscanf(line, "file1 %u %zu", &id, &count) == 2 &&
                      count <= 2)) &&
           count && count <= 524289 && update_paths(root, id, stage, old) &&
           steam_storage_update_directory(root, id, base);
  for (size_t i = 0; ok && i < count; i++) {
    if (!fgets(line, sizeof(line), fp) || !strchr(line, '\n') ||
        (line[0] != '0' && line[0] != '1') || line[1] != '\t') {
      ok = 0;
      break;
    }
    int existed = line[0] == '1';
    char *source = line + 2, *dest = strchr(source, '\t');
    if (!dest) {
      ok = 0;
      break;
    }
    *dest++ = 0;
    dest[strcspn(dest, "\n")] = 0;
    if (!steam_content_path(source) || !steam_content_path(dest) ||
        !update_pair(source, dest, !single && i + 1 == count) ||
        !path(src, sizeof(src), stage, source) ||
        !path(dst, sizeof(dst), base, dest) ||
        snprintf(backup, sizeof(backup), "%s/%zu", old, i) >=
            (int)sizeof(backup)) {
      ok = 0;
      break;
    }
    int b = update_kind(backup);
    if (action == UPDATE_CLEAN) {
      ok = b == 0 || (b == 1 && !unlink(backup));
      continue;
    }
    int s = update_kind(src), d = update_kind(dst);
    if (s < 0 || d < 0 || b < 0) {
      ok = 0;
      break;
    }
    if (action == UPDATE_APPLY) {
      ok = s && !b && d == existed && parents(dst) &&
           (!existed || !rename(dst, backup)) && !rename(src, dst);
    } else {
      /* A completed rename consumes the staged file. Moving it back also
       * makes rollback resumable if interrupted yet again. */
      if (!s) {
        if (!d || (existed && !b) || rename(dst, src)) {
          ok = 0;
          break;
        }
        d = 0;
      }
      if (b)
        ok = existed && !d && !rename(backup, dst);
      else
        ok = d == existed;
    }
  }
  if (ferror(fp) || fgetc(fp) != EOF)
    ok = 0;
  fclose(fp);
  return ok;
}

int steam_update_recover(const char *root) {
  char pending[1024], done[1024];
  if (!path(pending, sizeof(pending), root, UPDATE_PENDING) ||
      !path(done, sizeof(done), root, UPDATE_DONE))
    return 0;
  int p = update_kind(pending), d = update_kind(done);
  if (p < 0 || d < 0 || (p && d))
    return 0;
  if (p)
    return update_replay(root, pending, UPDATE_ROLLBACK) && !unlink(pending);
  if (d)
    return update_replay(root, done, UPDATE_CLEAN) && !unlink(done);
  return 1;
}

static int update_row(FILE *fp, const char *final, const char *src,
                      const char *dst) {
  char target[1024];
  if (!path(target, sizeof(target), final, dst))
    return 0;
  int existed = update_kind(target);
  return existed >= 0 && fprintf(fp, "%d\t%s\t%s\n", existed, src, dst) > 0;
}

static int update_commit(const char *root, uint32_t id, const char *final,
                         const struct missing_plan *plan) {
  char tmp[1024], pending[1024], done[1024], old[1024], stage[1024],
      recorded[512];
  if (!steam_storage_update_directory(root, id, recorded) ||
      strcmp(recorded, final) || !update_paths(root, id, stage, old) ||
      !mkdirs(old) || !path(tmp, sizeof(tmp), root, "steam/update.tmp") ||
      !regular_or_missing(tmp) ||
      !path(pending, sizeof(pending), root, UPDATE_PENDING) ||
      update_kind(pending) != 0 ||
      !path(done, sizeof(done), root, UPDATE_DONE) || update_kind(done) != 0)
    return 0;
  FILE *fp = fopen(tmp, "wb");
  if (!fp)
    return 0;
  /* Nonempty plans publish one verified file (and optionally its SDK
   * mirror). An empty plan publishes only the final install marker. */
  if (plan->count > 1) {
    fclose(fp);
    return 0;
  }
  size_t count = 1;
  for (size_t i = 0; i < plan->count; i++)
    count += plan->files[i].mirror;
  int ok = fprintf(fp, "%s %u %zu\n", plan->count ? "file1" : "update1", id,
                   count) > 0;
  for (size_t i = 0; ok && i < plan->count; i++) {
    const struct missing_entry *e = &plan->files[i];
    ok = update_row(fp, final, e->path, e->destination);
    if (ok && e->mirror)
      ok = update_row(fp, final, e->destination, e->path);
  }
  if (ok)
    ok = (plan->count || update_row(fp, final, UPDATE_MARKER, UPDATE_MARKER)) &&
         !fflush(fp) && !fsync(fileno(fp));
  if (fclose(fp) || !ok || rename(tmp, pending))
    return 0;
  if (!update_replay(root, pending, UPDATE_APPLY) || rename(pending, done)) {
    steam_update_recover(root);
    return 0;
  }
  return steam_update_recover(root);
}

/* Read back the final bytes even for files retained from a previous attempt. */
static unsigned update_verify(const struct missing_plan *plan,
                              const char *stage, struct steam_download_view *v,
                              const struct steam_install_callbacks *cb) {
  v->state = STEAM_DOWNLOAD_VERIFYING;
  if (plan->count != 1 || v->downloaded < plan->files[0].size)
    return INSTALL_CORRUPT;
  v->downloaded -= plan->files[0].size;
  snprintf(v->file, sizeof(v->file), "%.127s", plan->files[0].path);
  progress(cb, v);
  for (size_t i = 0; i < plan->count; i++) {
    const struct missing_entry *e = &plan->files[i];
    char file[1024], duplicate[1024];
    struct stat st;
    unsigned char sha[20];
    if (!tick(cb))
      return INSTALL_CANCELLED;
    if (!path(file, sizeof(file), stage, e->path) || lstat(file, &st) ||
        !S_ISREG(st.st_mode) || (uint64_t)st.st_size != e->size)
      return INSTALL_IO;
    if (e->size) {
      unsigned error = hash_installed_file(file, sha, cb, v);
      if (error)
        return error;
      if (memcmp(sha, e->sha, 20))
        return INSTALL_CORRUPT;
    }
    if (e->mirror) {
      if (!path(duplicate, sizeof(duplicate), stage, e->destination) ||
          !regular_or_missing(duplicate))
        return INSTALL_IO;
      FILE *in = fopen(file, "rb"), *out = fopen(duplicate, "wb");
      unsigned char buf[8192];
      size_t n;
      int ok = in && out;
      while (ok && (n = fread(buf, 1, sizeof(buf), in)))
        ok = fwrite(buf, 1, n, out) == n;
      if (ok)
        ok = !ferror(in) && !fflush(out) && !fsync(fileno(out));
      if (in)
        fclose(in);
      if (out && fclose(out))
        ok = 0;
      if (!ok)
        return INSTALL_IO;
    }
    progress(cb, v);
  }
  return 0;
}
