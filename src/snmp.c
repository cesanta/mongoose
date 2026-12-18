#include "snmp.h"
#include "event.h"
#include "iobuf.h"
#include "log.h"
#include "printf.h"
#include "util.h"

#define MGI_SNMP_MAX 1400  // Maximum reply size, fits in one Ethernet frame

// Agent state for one event. The handler sees only the public part
struct snmp_msg {
  struct mg_snmp_message m;  // Public part, passed as ev_data. Must be first
  struct mg_iobuf *buf;      // GET: answer string. NULL for SET
  char oid[64];              // Answer OID, set by mg_snmp_reply()
  enum mg_snmp_type type;    // Answer type, MG_SNMP_NONE if no answer
  int64_t num;               // Answer number
};

// Parses a BER element at *p with the given tag, or any tag if tag is 0.
// Sets *v and *n to its value and moves *p past it. Returns false on error
static bool snmp_tlv(const uint8_t **p, const uint8_t *end, uint8_t tag,
                     const uint8_t **v, size_t *n) {
  const uint8_t *s = *p;
  size_t i, h = 2, len = (size_t) (end - s);
  if (len < 2 || (tag != 0 && s[0] != tag)) return false;
  *n = s[1];
  if (s[1] & 0x80) {
    h += s[1] & 0x7f;
    if (h > 4 || h > len) return false;  // At most 2 length bytes
    for (*n = 0, i = 2; i < h; i++) *n = (*n << 8) | s[i];
  }
  if (h + *n > len) return false;
  *v = s + h, *p = s + h + *n;
  return true;
}

// Sets the 2-byte length of each element started at offsets ofs[0..n) with a
// 4-byte header {tag, 0x82, 0, 0}, ending at the end of io
static void snmp_len(struct mg_iobuf *io, const size_t *ofs, size_t n) {
  while (n-- > 0) {
    size_t len = io->len - ofs[n] - 4;
    if (io->len < ofs[n] + 4) continue;  // Header was not added: out of memory
    io->buf[ofs[n] + 2] = (uint8_t) (len >> 8);
    io->buf[ofs[n] + 3] = (uint8_t) len;
  }
}

// Appends an integer with the given tag, in minimal two's complement form
static void snmp_int(struct mg_iobuf *io, uint8_t tag, int64_t v) {
  uint8_t buf[10];
  uint64_t u = (uint64_t) v;
  int s = 56, i = 2;
  while (s > 0) {
    uint8_t hi = (uint8_t) (u >> s), lo = (uint8_t) (u >> (s - 8));
    if ((hi != 0 || (lo & 0x80)) && (hi != 0xff || !(lo & 0x80))) break;
    s -= 8;  // Skip redundant leading byte
  }
  buf[0] = tag;
  for (; s >= 0; s -= 8) buf[i++] = (uint8_t) (u >> s);
  buf[1] = (uint8_t) (i - 2);
  mg_iobuf_add(io, io->len, buf, (size_t) i);
}

// Converts a BER OID to dotted form in buf. Returns its length, or 0 on error
static size_t snmp_oid(const uint8_t *p, size_t n, char *buf, size_t len) {
  size_t i, ofs = 0;
  uint32_t v = 0;
  for (i = 0; i < n && ofs < len; i++) {
    v = (v << 7) | (p[i] & 0x7f);
    if (p[i] & 0x80) continue;  // Arc continues in the next byte
    if (ofs == 0) {
      unsigned a = v < 80 ? v / 40 : 2, b = v < 80 ? v % 40 : v - 80;
      ofs = mg_snprintf(buf, len, "%u.%u", a, b);  // First two arcs
    } else {
      ofs += mg_snprintf(buf + ofs, len - ofs, ".%u", (unsigned) v);
    }
    v = 0;
  }
  return n > 0 && ofs < len && !(p[n - 1] & 0x80) ? ofs : 0;
}

// Appends a dotted OID s in BER form
static void snmp_add_oid(struct mg_iobuf *io, const char *s) {
  uint8_t buf[80], tmp[5];
  size_t i, k, n = 2;
  uint32_t v, first = 0;
  for (i = 0; *s != '\0' && n + sizeof(tmp) <= sizeof(buf); i++) {
    for (v = 0; *s >= '0' && *s <= '9'; s++) v = v * 10 + (uint32_t) (*s - '0');
    if (*s != '\0') s++;  // Skip the dot
    if (i == 0) {
      first = v;
      continue;
    }
    if (i == 1) v += first * 40;  // First two arcs share one value
    for (k = 0; k == 0 || v > 0; v >>= 7) tmp[k++] = (uint8_t) (v & 0x7f);
    while (k > 0) k--, buf[n++] = (uint8_t) (tmp[k] | (k > 0 ? 0x80 : 0));
  }
  buf[0] = 0x06, buf[1] = (uint8_t) (n - 2);
  mg_iobuf_add(io, io->len, buf, n);
}

int mg_snmp_cmp(const char *a, const char *b) {
  for (;;) {
    uint32_t x = 0, y = 0;
    if (*a == '\0' || *b == '\0') return (*a != '\0') - (*b != '\0');
    while (*a >= '0' && *a <= '9') x = x * 10 + (uint32_t) (*a++ - '0');
    while (*b >= '0' && *b <= '9') y = y * 10 + (uint32_t) (*b++ - '0');
    if (x != y) return x < y ? -1 : 1;
    if (*a != '\0') a++;  // Skip the dot
    if (*b != '\0') b++;
  }
}

void mg_snmp_reply(struct mg_snmp_message *m, const char *oid,
                   enum mg_snmp_type type, int64_t num, const char *fmt, ...) {
  struct snmp_msg *s = (struct snmp_msg *) m;
  size_t n = strlen(oid);
  if (n >= sizeof(s->oid)) return;  // OID too long
  memcpy(s->oid, oid, n + 1);
  s->type = type, s->num = num;
  if (s->buf == NULL) {
    MG_DEBUG(("%s set", oid));  // SET confirmed
    return;
  }
  s->buf->len = 0;
  if (type == MG_SNMP_STRING && fmt != NULL) {
    va_list ap;
    va_start(ap, fmt);
    mg_vxprintf(mg_pfn_iobuf, s->buf, fmt, &ap);
    va_end(ap);
    MG_DEBUG(("%s%s%s %.*s", m->next ? m->oid : "", m->next ? " -> " : "", oid,
              s->buf->len, s->buf->buf));
  } else {
    MG_DEBUG(("%s%s%s %lld", m->next ? m->oid : "", m->next ? " -> " : "", oid,
              num));
  }
}

// Answers one variable. oid is a 64-byte buffer with the requested OID. For
// GETNEXT, replaces it with the answer. Returns true if a value was found
static bool snmp_var(struct mg_connection *c, struct mg_iobuf *io,
                     struct mg_iobuf *str, char *oid, bool next,
                     uint8_t version) {
  struct snmp_msg s;
  size_t ofs[2];
  int cmp;
  bool found;
  memset(&s, 0, sizeof(s));
  s.m.oid = oid, s.m.next = next, s.buf = str;
  mg_call(c, MG_EV_SNMP_GET, &s);
  cmp = s.type == MG_SNMP_NONE ? -1 : mg_snmp_cmp(s.oid, oid);
  found = next ? cmp > 0 : cmp == 0;  // GETNEXT must move forward
  if (found) memcpy(oid, s.oid, sizeof(s.oid));
  ofs[0] = io->len;
  mg_iobuf_add(io, io->len, "\x30\x82\x00\x00", 4);  // Variable binding
  snmp_add_oid(io, oid);
  if (!found) {
    // v1: NULL, the caller sets noSuchName. v2c: endOfMibView or noSuchObject
    mg_iobuf_add(io, io->len,
                 version == 0 ? "\x05\x00" : next ? "\x82\x00" : "\x80\x00", 2);
  } else if (s.type == MG_SNMP_STRING) {
    ofs[1] = io->len;
    mg_iobuf_add(io, io->len, "\x04\x82\x00\x00", 4);
    mg_iobuf_add(io, io->len, str->buf, str->len);
  } else {
    snmp_int(io, (uint8_t) s.type, s.num);
  }
  snmp_len(io, ofs, found && s.type == MG_SNMP_STRING ? 2 : 1);
  return found;
}

// Protocol handler: treats each received datagram as one GET, GETNEXT,
// GETBULK or SET request and sends the response. GET and GETNEXT are handled
// as GETBULK without repeaters
static void snmp_ev_handler(struct mg_connection *c, int ev, void *ev_data) {
  struct mg_iobuf io = {NULL, 0, 0, 64}, str = {NULL, 0, 0, 32};
  const uint8_t *p, *end, *ver, *id, *v, *q, *e, *o;
  char *oids = NULL;  // Request OIDs, dotted, 64 bytes each
  size_t i, r, n, on, nv = 0, nr = 0, mr = 0, verlen, idlen, es, ofs[3];
  size_t bad = 0, err = 0;  // Error status and index
  uint8_t version, pdu;

  if (ev != MG_EV_READ) return;
  p = c->recv.buf, end = p + c->recv.len;
  if (!snmp_tlv(&p, end, 0x30, &v, &n)) goto done;  // Message
  p = ver = v, end = v + n;
  if (!snmp_tlv(&p, end, 0x02, &v, &n) || n != 1) goto done;  // Version
  version = v[0];
  if (!snmp_tlv(&p, end, 0x04, &v, &n)) goto done;  // Community
  verlen = (size_t) (p - ver);
  pdu = p < end ? p[0] : 0;  // Get 0xa0, GetNext 0xa1, Set 0xa3, GetBulk 0xa5
  if (pdu != 0xa0 && pdu != 0xa1 && pdu != 0xa3 && (pdu != 0xa5 || !version))
    goto done;  // GETBULK does not exist in v1
  if (!snmp_tlv(&p, end, pdu, &v, &n)) goto done;
  p = id = v, end = v + n;
  if (!snmp_tlv(&p, end, 0x02, &v, &n)) goto done;  // Request ID
  idlen = (size_t) (p - id);
  if (!snmp_tlv(&p, end, 0x02, &v, &n)) goto done;  // GETBULK non-repeaters
  if (n == 0 || !(v[0] & 0x80)) while (n-- > 0) nr = (nr << 8) | *v++;
  if (!snmp_tlv(&p, end, 0x02, &v, &n)) goto done;  // GETBULK max-repetitions
  if (n == 0 || !(v[0] & 0x80)) while (n-- > 0) mr = (mr << 8) | *v++;
  if (!snmp_tlv(&p, end, 0x30, &v, &n)) goto done;  // Variable list
  p = v, end = v + n;
  for (q = p; q < end; nv++) {
    if (!snmp_tlv(&q, end, 0x30, &v, &n)) goto done;
  }
  if (nv > 0 && (oids = (char *) mg_calloc(nv, 64)) == NULL) goto done;

  // Decode OIDs. For SET, apply each variable until the first error
  for (q = p, i = 0; i < nv; i++) {
    snmp_tlv(&q, end, 0x30, &v, &n), e = v + n;
    if (!snmp_tlv(&v, e, 0x06, &o, &on)) goto done;
    if (snmp_oid(o, on, oids + i * 64, 64) == 0) goto done;
    if (pdu == 0xa3 && err == 0) {
      struct snmp_msg s;
      memset(&s, 0, sizeof(s));
      s.m.oid = oids + i * 64;
      s.m.type = (enum mg_snmp_type) (v < e ? v[0] : 0);
      if (!snmp_tlv(&v, e, 0, &o, &on)) goto done;
      s.m.str = mg_str_n((const char *) o, on);
      if (s.m.type != MG_SNMP_STRING && on > 0 && on <= 9) {
        uint64_t u = o[0] & 0x80 ? ~(uint64_t) 0 : 0;  // Sign-extend
        while (on-- > 0) u = (u << 8) | *o++;
        s.m.num = (int64_t) u;
      }
      mg_call(c, MG_EV_SNMP_SET, &s);
      if (s.type == MG_SNMP_NONE || mg_snmp_cmp(s.oid, s.m.oid) != 0) {
        err = version == 0 ? 2 : 17, bad = i + 1;  // noSuchName, notWritable
      }
    }
  }

  ofs[0] = io.len;
  mg_iobuf_add(&io, io.len, "\x30\x82\x00\x00", 4);  // Message
  mg_iobuf_add(&io, io.len, ver, verlen);            // Version, community
  ofs[1] = io.len;
  mg_iobuf_add(&io, io.len, "\xa2\x82\x00\x00", 4);  // GetResponse PDU
  mg_iobuf_add(&io, io.len, id, idlen);
  es = io.len;
  mg_iobuf_add(&io, io.len, "\x02\x01\x00\x02\x01\x00", 6);  // Error fields
  ofs[2] = io.len;
  mg_iobuf_add(&io, io.len, "\x30\x82\x00\x00", 4);  // Variable list
  if (pdu == 0xa3) {
    mg_iobuf_add(&io, io.len, p, (size_t) (end - p));  // SET: as received
  } else {
    if (pdu != 0xa5) nr = nv, mr = 0;
    for (i = 0; i < nv && i < nr; i++) {
      if (!snmp_var(c, &io, &str, oids + i * 64, pdu != 0xa0, version) &&
          version == 0 && bad == 0) {
        bad = i + 1, err = 2;  // v1: noSuchName
      }
    }
    for (r = 0; r < mr; r++) {
      bool more = false;
      for (i = nr; i < nv; i++) {
        size_t len = io.len;
        if (snmp_var(c, &io, &str, oids + i * 64, true, version)) more = true;
        if (io.len > MGI_SNMP_MAX) {
          io.len = len, more = false;  // Does not fit: drop it and stop
          break;
        }
      }
      if (!more) break;  // All repeaters are past the end of the MIB
    }
  }
  if (io.len > MGI_SNMP_MAX) io.len = ofs[2] + 4, err = 1, bad = 0;  // tooBig
  if (err != 0 && es + 6 <= io.len) {
    io.buf[es + 2] = (uint8_t) err;
    io.buf[es + 5] = (uint8_t) (bad < 128 ? bad : 0);
  }
  snmp_len(&io, ofs, 3);
  mg_send(c, io.buf, io.len);
done:
  if (oids != NULL) mg_free(oids);
  mg_iobuf_free(&io);
  mg_iobuf_free(&str);
  mg_iobuf_del(&c->recv, 0, c->recv.len);
  (void) ev_data;
}

struct mg_connection *mg_snmp_listen(struct mg_mgr *mgr, const char *url,
                                     mg_event_handler_t fn, void *fn_data) {
  struct mg_connection *c = mg_listen(mgr, url, fn, fn_data);
  if (c != NULL) c->pfn = snmp_ev_handler;
  return c;
}
