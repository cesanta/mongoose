#pragma once

#include "fmt.h"
#include "net.h"

// SNMP value types, equal to their ASN.1 tags
enum mg_snmp_type {
  MG_SNMP_NONE = 0,         // No value
  MG_SNMP_INTEGER = 0x02,   // Signed integer
  MG_SNMP_STRING = 0x04,    // Octet string
  MG_SNMP_COUNTER = 0x41,   // Counter32
  MG_SNMP_GAUGE = 0x42,     // Gauge32
  MG_SNMP_TIMETICKS = 0x43  // Hundredths of a second
};

// SNMP request for one variable: ev_data for MG_EV_SNMP_GET and
// MG_EV_SNMP_SET. See tutorials/udp/snmp
struct mg_snmp_message {
  const char *oid;         // Requested OID, e.g. "1.3.6.1.2.1.1.5.0"
  bool next;               // GET: answer with the first OID after oid
  enum mg_snmp_type type;  // SET: new value type
  int64_t num;             // SET: new numeric value
  struct mg_str str;       // SET: new string value
};

// Starts an SNMP v1/v2c agent. See tutorials/udp/snmp
struct mg_connection *mg_snmp_listen(struct mg_mgr *mgr, const char *url,
                                     mg_event_handler_t fn, void *fn_data);

// Compares dotted OIDs a and b as numbers. Returns <0, 0 or >0
int mg_snmp_cmp(const char *a, const char *b);

// Answers GET, or confirms SET. Strings use fmt, numbers use num.
// See tutorials/udp/snmp
void mg_snmp_reply(struct mg_snmp_message *m, const char *oid,
                   enum mg_snmp_type type, int64_t num, const char *fmt, ...);
