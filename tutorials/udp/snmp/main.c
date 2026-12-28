// Copyright (c) 2026 Cesanta Software Limited
// All rights reserved
//
// Example SNMP agent.
//    1. Run `make`. This builds and starts an SNMP agent on port 1234
//    2. Run `snmpget -v2c -c public localhost:1234 1.3.6.1.2.1.1.5.0`
//    3. Run `snmpwalk -v2c -c public localhost:1234 .1`
//    4. Run `snmpbulkwalk -v2c -c public localhost:1234 .1`
//    5. Run `snmpset -v2c -c public localhost:1234 1.3.6.1.2.1.1.5.0 s hello`

#include "mongoose.h"

static const char *s_listen_url = "udp://0.0.0.0:1234";

// MIB variables, in any order. String variables are writable
static struct mib_entry {
  const char *oid;         // OID
  enum mg_snmp_type type;  // Value type
  int64_t num;             // Numeric value
  char str[64];            // String value
} s_mib[] = {
    {"1.3.6.1.2.1.1.5.0", MG_SNMP_STRING, 0, "mongoose"},  // sysName
    {"1.3.6.1.2.1.1.3.0", MG_SNMP_TIMETICKS, 0, ""},       // sysUpTime
    {"1.3.6.1.2.1.1.4.0", MG_SNMP_STRING, 0, "admin"},     // sysContact
};

// Returns the MIB entry for oid, or if next is true the first one after it.
// Returns NULL if not found
static struct mib_entry *lookup(const char *oid, bool next) {
  struct mib_entry *e = NULL;
  size_t i;
  for (i = 0; i < sizeof(s_mib) / sizeof(s_mib[0]); i++) {
    int cmp = mg_snmp_cmp(s_mib[i].oid, oid);
    if (!next && cmp == 0) return &s_mib[i];
    if (next && cmp > 0 &&
        (e == NULL || mg_snmp_cmp(s_mib[i].oid, e->oid) < 0)) {
      e = &s_mib[i];  // Smallest OID after oid so far
    }
  }
  return e;
}

// Answers SNMP requests from s_mib
static void snmp_ev_handler(struct mg_connection *c, int ev, void *ev_data) {
  struct mg_snmp_message *m = (struct mg_snmp_message *) ev_data;
  struct mib_entry *e;
  if (ev == MG_EV_SNMP_GET) {
    s_mib[1].num = (int64_t) (mg_millis() / 10);  // Refresh sysUpTime
    e = lookup(m->oid, m->next);
    if (e != NULL) mg_snmp_reply(m, e->oid, e->type, e->num, "%s", e->str);
  } else if (ev == MG_EV_SNMP_SET) {
    e = lookup(m->oid, false);
    if (e != NULL && e->type == MG_SNMP_STRING && m->type == e->type &&
        m->str.len < sizeof(e->str)) {  // Only strings are writable
      mg_snprintf(e->str, sizeof(e->str), "%.*s", m->str.len, m->str.buf);
      mg_snmp_reply(m, e->oid, e->type, e->num, "%s", e->str);  // Confirm
    }
  }
  (void) c;
}

int main(void) {
  struct mg_mgr mgr;

  mg_mgr_init(&mgr);
  mg_snmp_listen(&mgr, s_listen_url, snmp_ev_handler, NULL);

  for (;;) {
    mg_mgr_poll(&mgr, 1000);
  }

  mg_mgr_free(&mgr);
  return 0;
}
