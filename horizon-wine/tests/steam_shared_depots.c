/* Exercise the normal app-info request/parser path with synthetic metadata. */
#include "../source/steam/steam_backend.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned int fetches;
static const char *apps[16];
static unsigned char response[4096];

int steam_cm_call(struct steam_cm *cm, enum steam_service type, uint64_t account,
                  uint32_t session, uint64_t job, const void *data, size_t size,
                  struct steam_cm_message *out) {
  (void)cm; (void)type; (void)account; (void)session; (void)job;
  (void)data; (void)size; (void)out;
  assert(0);
  return 0;
}
unsigned int steam_cm_error(const struct steam_cm *cm) { (void)cm; return 6; }
int steam_cm_request(struct steam_cm *cm, uint32_t type, uint64_t account, uint32_t session,
                     uint64_t job, const void *data, size_t size, struct steam_cm_message *out) {
  struct steam_wire_reader req = {data, size, 0, 0};
  struct steam_wire_field f;
  unsigned char entry[3072];
  struct steam_wire_writer e = {entry, sizeof(entry), 0, 0}, r = {response, sizeof(response), 0, 0};
  (void)cm; (void)account; (void)session; (void)job;
  if (type == 8905) {
    *out = (struct steam_cm_message){.type = 8906};
    return 1;
  }
  assert(type == 8903 && steam_wire_next(&req, &f) == 1 && f.number == 2 && f.type == 2);
  req = (struct steam_wire_reader){f.data, f.size, 0, 0};
  assert(steam_wire_next(&req, &f) == 1 && f.number == 1 && f.type == 0 && f.integer < 16);
  ++fetches;
  if (!apps[f.integer]) return 0;
  assert(steam_wire_uint(&e, 1, f.integer));
  assert(steam_wire_bytes(&e, 5, apps[f.integer], strlen(apps[f.integer])));
  assert(steam_wire_bytes(&r, 1, entry, e.size));
  *out = (struct steam_cm_message){.type = 8904, .body = response, .body_size = r.size};
  return 1;
}

#define APP(x) "\"appinfo\" { \"depots\" { " x " } }"
#define REF(id,src) "\"" #id "\" { \"depotfromapp\" \"" #src "\" } "
#define PUBLIC(gid_,size_) "\"manifests\" { \"public\" { \"gid\" \"" #gid_ "\" \"size\" \"" #size_ "\" } } "
int main(void) {
  struct steam_backend b = {0};
  struct steam_app app;
  apps[1] = APP(REF(101,2) REF(102,2)
                "\"103\" { \"optional\" \"1\" \"depotfromapp\" \"2\" " PUBLIC(44,1000) "}"
                "\"104\" { \"config\" { \"osarch\" \"arm\" } " PUBLIC(48,4) "}"
                "\"105\" { \"config\" { \"oslist\" \"  \" \"osarch\" \"\" } " PUBLIC(49,4) "}");
  apps[2] = APP(REF(101,3)
                "\"102\" { \"config\" { \"osarch\" \"32\" } " PUBLIC(42,8) "}"
                "\"999\" { \"config\" { \"osarch\" \"64\" } " PUBLIC(43,20) "}");
  apps[3] = APP("\"101\" { " PUBLIC(41,16) "}");
  assert(steam_backend_app(&b, 1, &app) && app.count == 4);
  assert(steam_backend_resolve_depots(&b, &app) && !b.error && fetches == 3);
  assert(app.depots[0].id == 103 && app.depots[0].manifest == 44 && app.depots[0].optional);
  assert(app.depots[1].id == 101 && app.depots[1].source_app == 2 && app.depots[1].manifest == 41);
  assert(app.depots[2].id == 102 && app.depots[2].manifest == 42 && app.depots[3].id == 105);
  assert(app.total_size == 28 && steam_backend_resolve_depots(&b, &app) && fetches == 3);
  app.depots[1].size = UINT64_MAX;
  assert(!steam_backend_resolve_depots(&b, &app) && b.error == 3002);

  apps[1] = APP(REF(101,2));
  apps[3] = APP(REF(101,2));
  fetches = 0;
  assert(steam_backend_app(&b, 1, &app));
  assert(!steam_backend_resolve_depots(&b, &app) && b.error == 3002 && fetches == 3);
  apps[2] = APP(REF(101,1));
  assert(!steam_backend_resolve_depots(&b, &app) && b.error == 3002);
  apps[2] = APP(REF(102,1));
  assert(!steam_backend_resolve_depots(&b, &app) && b.error);
  apps[2] = APP("\"101\" { \"depotfromapp\" \"3\" \"manifests\" { \"beta\" { \"gid\" \"7\" } } }");
  assert(!steam_backend_resolve_depots(&b, &app) && b.error == 3002);
  apps[2] = NULL;
  assert(!steam_backend_resolve_depots(&b, &app) && b.error == 2006);
  apps[1] = APP("\"101\" { \"config\" { \"osarch\" \"32\" } " PUBLIC(41,16) "}"
                "\"102\" { \"config\" { \"osarch\" \"64\" } }");
  assert(steam_backend_app(&b, 1, &app) && app.count == 1 && app.depots[0].id == 101);
  puts("Steam shared depots passed grouped lookups, exact IDs, architecture fallback, cycles and size checks");
}
