/* Included by steam_update.h. Cache only local digests. All paths, chunk
 * boundaries, target hashes and sizes come from the current Steam manifests.
 * Records are read in manifest order and never supply lengths or offsets. */
struct scan_report {
  FILE *in, *out;
  char name[1024], tmp[1024];
};
static void report_open(struct scan_report *report, const char *cache) {
  if (!path(report->name, sizeof(report->name), cache, "update-scan-v1.bin") ||
      !path(report->tmp, sizeof(report->tmp), cache, "update-scan-v1.tmp") ||
      !regular_or_missing(report->name) || !regular_or_missing(report->tmp))
    return;
  report->in = fopen(report->name, "rb");
  report->out = fopen(report->tmp, "wb");
}
static int report_close(struct scan_report *report, int publish) {
  if (report->in)
    fclose(report->in);
  report->in = NULL;
  if (!report->out)
    return 0;
  FILE *fp = report->out;
  report->out = NULL;
  int ok = publish && !ferror(fp) && !fflush(fp) && !fsync(fileno(fp));
  if (fclose(fp))
    ok = 0;
  if (ok && !rename(report->tmp, report->name))
    return 1;
  /* Some SD filesystems do not support replacing a destination. Losing a
   * cache during replacement only causes a fresh scan. */
  if (ok && update_kind(report->name) == 1 && !unlink(report->name) &&
      !rename(report->tmp, report->name))
    return 1;
  unlink(report->tmp);
  return 0;
}

/* FAT timestamps can be coarse or unavailable. Include samples at both
 * ends and the middle. If a probe fails, fall back to normal scanning. */
static int report_key(unsigned char key[20], const char *name, FILE *fp,
                      const struct stat *st, uint64_t version,
                      const struct steam_manifest_file *mapping,
                      const struct steam_chunk *chunks, size_t count,
                      unsigned char *buf) {
  struct steam_sha1 h;
  steam_sha1_begin(&h);
  steam_sha1_update(&h, name, strlen(name) + 1);
  steam_sha1_update(&h, &version, sizeof(version));
  steam_sha1_update(&h, mapping->sha, 20);
  int64_t metadata[] = {st->st_size, st->st_mtime, st->st_ctime};
  steam_sha1_update(&h, metadata, sizeof(metadata));
  for (size_t j = 0; j < count; j++)
    steam_sha1_update(&h, &chunks[j].original, sizeof(chunks[j].original));
  size_t n = st->st_size < 4096 ? (size_t)st->st_size : 4096;
  int ok = 1;
  for (int i = 0; n && i < 3; i++) {
    uint64_t off = ((uint64_t)st->st_size - n) * i / 2;
    if (off > LONG_MAX || fseek(fp, (long)off, SEEK_SET) ||
        fread(buf, 1, n, fp) != n) {
      ok = 0;
      break;
    }
    steam_sha1_update(&h, buf, n);
    if ((uint64_t)st->st_size == n)
      break;
  }
  steam_sha1_end(&h, key);
  clearerr(fp);
  return !fseek(fp, 0, SEEK_SET) && ok;
}
