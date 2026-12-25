/* One launch at a time. The Windows client scans its own steamapps directory,
 * while the updater owns the actual installation elsewhere on the card.
 * Publish only metadata from a completed CorkDeck install. */
#include <fcntl.h>
#include <dirent.h>
#include <sys/types.h>

static char engine_install_root[1024], engine_manifest_path[1024], engine_mount[192];
static char engine_manifest[16384];
static unsigned engine_mount_len, engine_mount_hits;
static int engine_manifest_created, engine_mount_created;
static char engine_mount_dir[1024], engine_created_logs[1024];

/* A cold client requests app metadata only after sign-in. Give its
 * background pump time for both the metadata and full-data requests. */
unsigned steam_engine_settle_ms(const char *folder)
{
    char path[1024];
    struct stat st;
    return join(path, folder, "appcache/appinfo.vdf") && !stat(path, &st) &&
           S_ISREG(st.st_mode) && st.st_size > 0 ? 3000 : 9000;
}

static int engine_manifest_matches(const char *path)
{
    FILE *f;
    struct stat s;
    char block[512];
    const char *p = engine_manifest;
    size_t left = strlen(p);
    if (lstat(path, &s) || !S_ISREG(s.st_mode) || s.st_size != (off_t)left ||
        !(f = fopen(path, "rb"))) return 0;
    while (left) {
        size_t n = left < sizeof(block) ? left : sizeof(block);
        if (fread(block, 1, n, f) != n || memcmp(block, p, n)) break;
        left -= n;
        p += n;
    }
    fclose(f);
    return !left;
}

/* Steam rewrites the ACF as soon as the game starts. Compare installation
 * identity, not its formatting, timestamps or other client-owned fields. */
static int engine_acf_token(FILE *f, char *out, size_t cap)
{
    int c;
    size_t n = 0;
    do c = fgetc(f); while (c == ' ' || c == '\t' || c == '\r' || c == '\n');
    if (c == EOF) return ferror(f) ? -1 : 0;
    if (c == '{' || c == '}') return c;
    if (c != '"') return -1;
    while ((c = fgetc(f)) != '"') {
        if (c == '\\') c = fgetc(f);
        if (c < 32 || n + 1 >= cap) return -1;
        out[n++] = (char)c;
    }
    out[n] = 0;
    return 1;
}

/* Steam lists shared installations by source app instead of manifest ID.
 * Older CorkDeck markers only identified the common redistributables by ID. */
static unsigned engine_common_source(uint64_t id)
{
    return ((id >= 228981 && id <= 228990) || id == 229020) ? 228980 : 0;
}

static int engine_client_manifest(unsigned app, uint64_t size, const uint64_t *ids,
                                  const uint64_t *manifests, const unsigned *sources, unsigned count)
{
    struct stat s;
    FILE *f;
    char key[256], value[1024], leaf[64];
    unsigned char seen[128] = {0};
    unsigned fields = 0, matched = 0, depot = count;
    int depth = 1, in_depots = 0, ok = 0;
    if (lstat(engine_manifest_path, &s) || !S_ISREG(s.st_mode) || s.st_size > 65536 ||
        !(f = fopen(engine_manifest_path, "rb"))) return 0;
    snprintf(leaf, sizeof(leaf), "CorkDeck-%u", app);
    if (engine_acf_token(f,key,sizeof(key)) != 1 || strcmp(key,"AppState") ||
        engine_acf_token(f,value,sizeof(value)) != '{') goto done;
    while (depth) {
        uint64_t number;
        int k = engine_acf_token(f,key,sizeof(key));
        if (k == '}') {
            if (in_depots == 1 && depth == 3 && !seen[depot]) goto done;
            if (depth == 2) in_depots = 0;
            --depth;
            continue;
        }
        if (k != 1) goto done;
        int v = engine_acf_token(f,value,sizeof(value));
        if (v != 1 && v != '{') goto done;
        if (depth == 1) {
            unsigned bit = 0;
            if (!strcmp(key,"InstalledDepots") || !strcmp(key,"SharedDepots")) {
                if (v != '{') goto done;
                in_depots = !strcmp(key,"InstalledDepots") ? 1 : 2;
                bit = in_depots == 1 ? 1 : 32;
            } else if (!strcmp(key,"installdir")) {
                if (v != 1 || strcmp(value,leaf)) goto done;
                bit = 2;
            } else if (!strcmp(key,"appid") || !strcmp(key,"SizeOnDisk") || !strcmp(key,"Universe")) {
                bit = !strcmp(key,"appid") ? 4 : !strcmp(key,"SizeOnDisk") ? 8 : 16;
                if (v != 1 || !legacy_number(value,UINT64_MAX,&number) ||
                    number != (bit == 4 ? app : bit == 8 ? size : 1)) goto done;
            }
            if (fields & bit) goto done;
            fields |= bit;
        } else if (in_depots && depth == 2) {
            if (!legacy_number(key,UINT32_MAX,&number)) goto done;
            for (depot = 0; depot < count && ids[depot] != number; ++depot) {}
            if (depot == count || seen[depot]) goto done;
            if (in_depots == 2) {
                if (v != 1 || !legacy_number(value,UINT32_MAX,&number) || number != sources[depot]) goto done;
                seen[depot] = 1;
                ++matched;
            } else if (v != '{') goto done;
        } else if (in_depots == 1 && depth == 3 && !strcmp(key,"manifest")) {
            if (v != 1 || seen[depot] || !legacy_number(value,UINT64_MAX,&number) ||
                number != manifests[depot]) goto done;
            seen[depot] = 1;
            ++matched;
        }
        if (v == '{' && ++depth > 12) goto done;
    }
    ok = (fields & 31) == 31 && matched == count && !engine_acf_token(f,key,sizeof(key));
done:
    fclose(f);
    return ok;
}

unsigned steam_engine_library_close(void)
{
    /* Never delete a manifest changed by the client or supplied by the user. */
    unsigned active = __atomic_exchange_n(&engine_mount_len, 0, __ATOMIC_ACQ_REL);
    if (active && engine_manifest_created && engine_manifest_matches(engine_manifest_path))
        unlink(engine_manifest_path);
    /* Only remove our empty directory, never descend into the game. */
    if (active && engine_mount_created) rmdir(engine_mount_dir);
    /* rmdir leaves nonempty directories and every existing log intact. */
    if (active && engine_created_logs[0] && directories(engine_created_logs)) rmdir(engine_created_logs);
    engine_created_logs[0] = 0;
    return __atomic_load_n(&engine_mount_hits, __ATOMIC_RELAXED);
}

static int engine_directory(const char *path)
{
    struct stat s;
    return (!mkdir(path, 0777) || errno == EEXIST) &&
           !lstat(path, &s) && S_ISDIR(s.st_mode);
}

/* Steam may open logs/service_log.txt relative to the process working
 * directory. Prepare that parent only for a validated mounted install.
 * A missing log destination must never prevent the program from running. */
static void engine_prepare_working_logs(const char *exe)
{
    char path[1024];
    const char *leaf = strrchr(exe, '/');
    if (!leaf || engine_created_logs[0] || (size_t)(leaf - exe) > sizeof(path) - sizeof("/logs")) return;
    memcpy(path, exe, leaf - exe);
    memcpy(path + (leaf - exe), "/logs", sizeof("/logs"));
    if (directories(path) && !mkdir(path, 0777)) strcpy(engine_created_logs, path);
}

/* Interrupted sessions may leave both the generated manifest and the
 * enumeration directory behind. Reuse only an empty real directory. */
static int engine_empty_mount(void)
{
    struct stat s;
    DIR *dir;
    struct dirent *entry;
    int empty;
    if (lstat(engine_mount_dir, &s) || !S_ISDIR(s.st_mode) ||
        !(dir = opendir(engine_mount_dir))) return 0;
    errno = 0;
    while ((entry = readdir(dir)))
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) break;
    empty = !entry && !errno;
    closedir(dir);
    return empty;
}

int steam_engine_library_open(const char *folder, const char *exe, unsigned app)
{
    char apps[1024], common[1024], marker[1024], line[1024], leaf[64], tmp[1024];
    char language[48] = "";
    uint64_t size = 0, ids[128], manifests[128];
    unsigned sources[128] = {0}, count = 0;
    int n, ok;
    FILE *f;
    struct stat s;
    if (!app || __atomic_load_n(&engine_mount_len, __ATOMIC_RELAXED) ||
        strlen(exe) >= sizeof(engine_install_root) || !regular(exe) ||
        !directories(exe) || steam_install_app_id(exe) != app) return 0;
    engine_manifest_created = 0;
    __atomic_store_n(&engine_mount_hits, 0, __ATOMIC_RELAXED);
    strcpy(engine_install_root, exe);
    for (unsigned depth = 0; ; ++depth) {
        char *slash = strrchr(engine_install_root, '/');
        if (depth >= 9 || !slash) return 0;
        *slash = 0;
        if (!join(marker, engine_install_root, "autorun-steam-install.ini")) return 0;
        if (regular(marker)) break;
    }
    if (!(f = fopen(marker, "rb"))) return 0;
    while (fgets(line, sizeof(line), f)) {
        if (!strchr(line, '\n') && !feof(f)) goto invalid;
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "size=", 5)) {
            if (size || !legacy_number(line + 5, UINT64_MAX, &size)) goto invalid;
        } else if (!strncmp(line, "language=", 9)) {
            const char *value = line + 9;
            if (strlen(value) < sizeof(language) &&
                strspn(value, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == strlen(value))
                strcpy(language, value);
        } else if (!strncmp(line, "depot.", 6)) {
            char *eq = strchr(line + 6, '=');
            if (!eq || count == 128) goto invalid;
            *eq++ = 0;
            if (!legacy_number(line + 6, UINT32_MAX, &ids[count]) ||
                !legacy_number(eq, UINT64_MAX, &manifests[count])) goto invalid;
            for (unsigned i = 0; i < count; ++i) if (ids[i] == ids[count]) goto invalid;
            ++count;
        } else if (!strncmp(line, "depot_source.", 13)) {
            uint64_t id, source;
            char *eq = strchr(line + 13, '=');
            if (!eq) goto invalid;
            *eq++ = 0;
            if (!legacy_number(line + 13, UINT32_MAX, &id) || !legacy_number(eq, UINT32_MAX, &source) ||
                source == app || !count || ids[count - 1] != id || sources[count - 1]) goto invalid;
            sources[count - 1] = (unsigned)source;
        }
    }
    if (ferror(f) || !size || !count) goto invalid;
    fclose(f);
    for (unsigned i = 0; i < count; ++i)
        if (!sources[i] && app != 228980) sources[i] = engine_common_source(ids[i]);

    if (!join(apps, folder, "steamapps") || !directories(apps) || !engine_directory(apps) ||
        !join(common, apps, "common") || !engine_directory(common)) return 0;
    snprintf(leaf, sizeof(leaf), "CorkDeck-%u", app);
    if (!join(engine_mount_dir, common, leaf)) return 0;
    n = snprintf(engine_mount, sizeof(engine_mount),
                 "switch\\wine\\steamworks-local\\valve-client\\steamapps\\common\\%s", leaf);
    if (n <= 0 || (size_t)n >= sizeof(engine_mount)) return 0;
    snprintf(leaf, sizeof(leaf), "appmanifest_%u.acf", app);
    if (!join(engine_manifest_path, apps, leaf)) return 0;
    const char *name = strrchr(engine_install_root, '/');
    name = name ? name + 1 : engine_install_root;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        if (*p < 32 || *p == 34 || *p == 92) return 0;
    size_t used = 0;
#define APPEND_ACF(...) do { \
    int len = snprintf(engine_manifest + used, sizeof(engine_manifest) - used, __VA_ARGS__); \
    if (len <= 0 || (size_t)len >= sizeof(engine_manifest) - used) return 0; \
    used += len; \
} while (0)
    APPEND_ACF("\"AppState\"\n{\n\t\"appid\" \"%u\"\n\t\"Universe\" \"1\"\n\t\"StateFlags\" \"4\"\n"
               "\t\"name\" \"%s\"\n\t\"installdir\" \"CorkDeck-%u\"\n\t\"SizeOnDisk\" \"%llu\"\n"
               "\t\"InstalledDepots\"\n\t{\n", app, name, app, (unsigned long long)size);
    unsigned shared = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (sources[i] == 228980) { ++shared; continue; }
        APPEND_ACF("\t\t\"%u\"\n\t\t{\n\t\t\t\"manifest\" \"%llu\"\n\t\t}\n",
                   (unsigned)ids[i], (unsigned long long)manifests[i]);
    }
    APPEND_ACF("\t}\n");
    if (shared) {
        APPEND_ACF("\t\"SharedDepots\"\n\t{\n");
        for (unsigned i = 0; i < count; ++i)
            if (sources[i] == 228980) APPEND_ACF("\t\t\"%u\" \"%u\"\n", (unsigned)ids[i], sources[i]);
        APPEND_ACF("\t}\n");
    }
    if (language[0])
        APPEND_ACF("\t\"UserConfig\"\n\t{\n\t\t\"language\" \"%s\"\n\t}\n"
                   "\t\"MountedConfig\"\n\t{\n\t\t\"language\" \"%s\"\n\t}\n", language, language);
    APPEND_ACF("}\n");
#undef APPEND_ACF
    if (!lstat(engine_manifest_path, &s)) {
        if (!engine_client_manifest(app, size, ids, manifests, sources, count)) return 0;
    } else {
        if (errno != ENOENT) return 0;
        snprintf(leaf, sizeof(leaf), ".corkdeck-%u.tmp", app);
        if (!join(tmp, apps, leaf)) return 0;
        int fd = open(tmp, O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd < 0) return 0;
        ok = write(fd, engine_manifest, used) == (ssize_t)used && !fsync(fd);
        if (close(fd) || !ok || !lstat(engine_manifest_path, &s) || errno != ENOENT ||
            rename(tmp, engine_manifest_path)) { unlink(tmp); return 0; }
        engine_manifest_created = 1;
    }
    /* Path translation alone cannot make the leaf visible to FindFirstFile.
     * Reserve a real directory only for enumeration, never shadow existing data. */
    engine_mount_created = !mkdir(engine_mount_dir, 0777);
    if (!engine_mount_created && (errno != EEXIST || engine_manifest_created || !engine_empty_mount())) {
        if (engine_manifest_created && engine_manifest_matches(engine_manifest_path))
            unlink(engine_manifest_path);
        return 0;
    }
    __atomic_store_n(&engine_mount_len, (unsigned)n, __ATOMIC_RELEASE);
    return count;
invalid:
    fclose(f);
    return 0;
}

/* Use Steam's published installation directory for the process too. The
 * updater, settings and saves still refer to the original files. Keep the
 * existing argument tail verbatim and leave both strings alone on failure. */
int steam_engine_library_launch(const char *exe, char *dos, size_t capacity, char *cmd, size_t cmd_size)
{
    char path[1024];
    const char *relative, *tail;
    size_t root, len, prefix, rest;
    int n;
    if (!__atomic_load_n(&engine_mount_len, __ATOMIC_ACQUIRE)) return 0;
    root = strlen(engine_install_root);
    if (strncmp(exe, engine_install_root, root) || exe[root] != '/') return 0;
    relative = exe + root + 1;
    if (!*relative || strpbrk(relative, "\\\":")) return 0;
    for (const char *p = relative; p; ) {
        size_t part = strcspn(p, "/");
        if (!part || (part == 1 && *p == '.') || (part == 2 && !strncmp(p, "..", 2))) return 0;
        p = p[part] ? p + part + 1 : NULL;
    }
    n = snprintf(path, sizeof(path), "Z:\\%s\\%s", engine_mount, relative);
    if (n <= 0 || (size_t)n >= sizeof(path) || (size_t)n >= capacity) return 0;
    for (char *p = path; *p; ++p) if (*p == '/') *p = '\\';

    tail = cmd + strspn(cmd, " \t");
    int quoted = *tail == '"';
    tail += quoted;
    len = strlen(dos);
    if (!len || strncasecmp(tail, dos, len)) return 0;
    tail += len;
    if (quoted && *tail++ != '"') return 0;
    if (*tail && *tail != ' ' && *tail != '\t') return 0;
    prefix = (size_t)n + 2;
    rest = strlen(tail) + 1;
    if (prefix + rest > cmd_size) return 0;
    memmove(cmd + prefix, tail, rest);
    cmd[0] = cmd[prefix - 1] = '"';
    memcpy(cmd + 1, path, n);
    memcpy(dos, path, n + 1);
    engine_prepare_working_logs(exe);
    return 1;
}

/* Called for absolute Z: paths only. Wine validates the remaining components. */
const char *wine_nx_engine_mount(const uint16_t *path, unsigned length, unsigned *skip)
{
    unsigned n = __atomic_load_n(&engine_mount_len, __ATOMIC_ACQUIRE);
    if (!n || length < n || (length > n && path[n] != '\\')) return NULL;
    for (unsigned i = 0; i < n; ++i) {
        unsigned c = path[i], d = (unsigned char)engine_mount[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        if (d >= 'A' && d <= 'Z') d += 32;
        if (c != d) return NULL;
    }
    __atomic_add_fetch(&engine_mount_hits, 1, __ATOMIC_RELAXED);
    *skip = n + (length > n);
    return engine_install_root;
}
