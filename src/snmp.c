#include "snmp.h"
#include "event.h"
#include "iobuf.h"
#include "log.h"
#include "printf.h"
#include "util.h"

#ifndef MG_ENABLE_SNMP_V1
#define MG_ENABLE_SNMP_V1 0
#endif
#ifndef MG_ENABLE_SNMP_SET
#define MG_ENABLE_SNMP_SET 0
#endif
#ifndef MG_SNMP_COMMUNITY
#define MG_SNMP_COMMUNITY ""  // Read-only community
#endif
#ifndef MG_SNMP_WRITE_COMMUNITY
#define MG_SNMP_WRITE_COMMUNITY ""  // Read-write community, requires SET
#endif

#define MGI_SNMP_MAX 1400  // Maximum reply size, fits in one Ethernet frame

// Agent state for one event. The handler sees only the public part
struct snmp_msg {
  struct mg_snmp_message m;  // Public part, passed as ev_data. Must be first
  struct mg_iobuf *buf;      // GET: answer string. NULL for SET
  char oid[64];              // Answer OID, set by mg_snmp_reply()
  enum mg_snmp_type type;    // Answer type, MG_SNMP_NONE if no answer
  // TODO(): Current public API can't propagate formatting errors
  bool failed;              // GET string formatting failed
  int64_t num;               // Answer number
};

static bool asn1_get_tlv(const uint8_t **p, const uint8_t *end, uint8_t tag,
                         const uint8_t **v, size_t *n);
static size_t asn1_put_int(uint8_t buf[10], uint8_t tag, int64_t v);
static bool asn1_get_oid_arc(const uint8_t **p, const uint8_t *end,
                             uint64_t *arc, uint64_t *first);
static size_t asn1_put_oid_arc(uint8_t *buf, uint64_t arc,
                               const uint64_t *first);

static bool snmp_add(struct mg_iobuf *io, const void *buf, size_t len) {
  return len <= MGI_SNMP_MAX - io->len &&
         (len == 0 || mg_iobuf_add(io, io->len, buf, len) == len);
}

// Sets the 2-byte length of each element started at offsets ofs[0..n) with a
// 4-byte header {tag, 0x82, 0, 0}, ending at the end of io
// snmp_var(), snmp_encode(), and snmp_version_encode() check header writes.
static void snmp_len(struct mg_iobuf *io, const size_t *ofs, size_t n) {
  while (n-- > 0) {
    size_t len = io->len - ofs[n] - 4;
    io->buf[ofs[n] + 2] = (uint8_t) (len >> 8);
    io->buf[ofs[n] + 3] = (uint8_t) len;
  }
}

// Converts a BER OID to dotted form in buf. Returns its length, or 0 on error
static size_t snmp_oid(const uint8_t *p, size_t n, char *buf, size_t len) {
  const uint8_t *end = p + n;
  uint64_t first, arc;
  size_t ofs;
  if (!asn1_get_oid_arc(&p, end, &arc, &first) || arc > 0xffffffffUL) return 0;
  ofs = mg_snprintf(buf, len, "%d.%lld", (int) first, (int64_t) arc);
  while (p < end && ofs < len) {
    if (!asn1_get_oid_arc(&p, end, &arc, NULL) || arc > 0xffffffffUL) return 0;
    ofs += mg_snprintf(buf + ofs, len - ofs, ".%lld", (int64_t) arc);
  }
  return p == end && ofs < len ? ofs : 0;
}

// Appends a dotted OID s in BER form
static bool snmp_add_oid(struct mg_iobuf *io, const char *s) {
  uint8_t buf[80];
  size_t i, n = 2;
  uint32_t arc;
  uint64_t first = 0;
  // snmp_var() supplies at most 63 chars. BER fits in that length plus 2 bytes.
  for (i = 0; *s != '\0'; i++) {
    for (arc = 0; *s >= '0' && *s <= '9'; s++) {
      arc = arc * 10 + (uint32_t) (*s - '0');
    }
    if (*s != '\0') s++;  // Skip the dot
    if (i == 0) {
      first = arc;
      continue;
    }
    n += asn1_put_oid_arc(buf + n, arc, i == 1 ? &first : NULL);
  }
  buf[0] = 0x06, buf[1] = (uint8_t) (n - 2);
  return snmp_add(io, buf, n);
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

// TODO(): Return formatting errors to callers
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
  s->buf->len = 0, s->failed = false;
  if (type == MG_SNMP_STRING && fmt != NULL) {
    size_t len;
    va_list ap1, ap2;
    va_start(ap1, fmt);
    len = mg_vsnprintf(NULL, 0, fmt, &ap1);
    va_end(ap1);
    s->failed = len > MGI_SNMP_MAX ||
                (len + 1 > s->buf->size && !mg_iobuf_resize(s->buf, len + 1));
    if (s->failed) return;
    va_start(ap2, fmt);
    n = mg_vsnprintf((char *) s->buf->buf, len + 1, fmt, &ap2);
    va_end(ap2);
    s->failed = n > len;
    if (s->failed) return;
    s->buf->len = n;
    MG_DEBUG(("%s%s%s %.*s", m->next ? m->oid : "", m->next ? " -> " : "", oid,
              (int) s->buf->len, (char *) s->buf->buf));
  } else {
    MG_DEBUG(("%s%s%s %lld", m->next ? m->oid : "", m->next ? " -> " : "", oid,
              num));
  }
}

// Answers one variable. oid is a 64-byte buffer with the requested OID. For
// GETNEXT, replaces it with the answer. Returns 1 for an encoded value, 0 for
// an encoded missing value, or -1 if the caller must discard a partial binding.
static int snmp_var(struct mg_connection *c, struct mg_iobuf *io,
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
  if (found && s.failed) return -1;
  if (found) memcpy(oid, s.oid, sizeof(s.oid));
  ofs[0] = io->len;
  if (!snmp_add(io, "\x30\x82\x00\x00", 4) || !snmp_add_oid(io, oid)) return -1;
  if (!found) {
    // v1: NULL, the caller sets noSuchName. v2c: endOfMibView or noSuchObject
    const char *v = version == 0 ? "\x05\x00" : next ? "\x82\x00" : "\x80\x00";
    if (!snmp_add(io, v, 2)) return -1;
  } else if (s.type == MG_SNMP_STRING) {
    ofs[1] = io->len;
    if (!snmp_add(io, "\x04\x82\x00\x00", 4) ||
        !snmp_add(io, str->buf, str->len))
      return -1;
  } else {
    uint8_t buf[10];
    // TODO(): Check the signed or unsigned 32-bit range for the reply type.
    size_t len = asn1_put_int(buf, (uint8_t) s.type, s.num);
    if (!snmp_add(io, buf, len)) return -1;
  }
  snmp_len(io, ofs, found && s.type == MG_SNMP_STRING ? 2 : 1);
  return found;
}

struct snmp_envelope {
  struct mg_str community;
  uint8_t version;
  bool write;
};

struct snmp_req {
  struct mg_str id, vars;
  uint32_t nr, mr;  // GETBULK non-repeaters and max-repetitions
  uint8_t pdu;
};

struct snmp_resp {
  struct mg_iobuf io;
  size_t err, bad;  // Error status and index
};

static bool snmp_version_decode(struct mg_str data, struct snmp_envelope *env,
                                struct mg_str *body) {
  const uint8_t *p = (const uint8_t *) data.buf, *end = p + data.len, *v;
  size_t n;
  if (!asn1_get_tlv(&p, end, 0x30, &v, &n) || p != end) return false;
  p = v, end = v + n;
  if (!asn1_get_tlv(&p, end, 0x02, &v, &n) || n != 1) return false;
  env->version = v[0];
  // TODO(): Verify the original v3 datagram before exposing the scoped PDU.
  // Discovery and security Reports bypass snmp_process().
  if (env->version != 1 && (!MG_ENABLE_SNMP_V1 || env->version != 0))
    return false;
  if (!asn1_get_tlv(&p, end, 0x04, &v, &n) || n == 0 || n > MGI_SNMP_MAX - 11)
    return false;
  env->community = mg_str_n((const char *) v, n);
  env->write = MG_ENABLE_SNMP_SET &&
               mg_strcmp(env->community, mg_str(MG_SNMP_WRITE_COMMUNITY)) == 0;
  *body = mg_str_n((const char *) p, (size_t) (end - p));
  return env->write ||
         mg_strcmp(env->community, mg_str(MG_SNMP_COMMUNITY)) == 0;
}

static bool snmp_decode(struct mg_str body, uint8_t version,
                        struct snmp_req *req) {
  const uint8_t *p = (const uint8_t *) body.buf, *end = p + body.len, *v, *id;
  size_t n;
  uint8_t pdu = p < end ? p[0] : 0;  // GET, GETNEXT, SET, GETBULK
  if (pdu != 0xa0 && pdu != 0xa1 && (pdu != 0xa3 || !MG_ENABLE_SNMP_SET) &&
      (pdu != 0xa5 || !version))
    return false;
  if (!asn1_get_tlv(&p, end, pdu, &v, &n) || p != end) return false;
  p = id = v, end = v + n;
  if (!asn1_get_tlv(&p, end, 0x02, &v, &n) || n == 0 || n > 4) return false;
  req->id = mg_str_n((const char *) id, (size_t) (p - id));
  if (!asn1_get_tlv(&p, end, 0x02, &v, &n) || n == 0 || n > 4) return false;
  if (!(v[0] & 0x80)) while (n-- > 0) req->nr = (req->nr << 8) | *v++;
  if (!asn1_get_tlv(&p, end, 0x02, &v, &n) || n == 0 || n > 4) return false;
  if (!(v[0] & 0x80)) while (n-- > 0) req->mr = (req->mr << 8) | *v++;
  if (!asn1_get_tlv(&p, end, 0x30, &v, &n) || p != end) return false;
  req->vars = mg_str_n((const char *) v, n), req->pdu = pdu;
  return true;
}

#if MG_ENABLE_SNMP_SET
static bool snmp_set(struct mg_connection *c, const struct snmp_envelope *env,
                     struct mg_str vars, struct snmp_resp *resp, size_t room) {
  const uint8_t *p = (const uint8_t *) vars.buf, *end = p + vars.len, *v, *val;
  struct snmp_msg s;
  char oid[sizeof(s.oid)];
  size_t n, len;
  bool v1 = env->version == 0;
  if (vars.len > room) {  // RFC-3416 4.2.5
    resp->err = 1;  // tooBig
    return !v1;
  }
  if (!asn1_get_tlv(&p, end, 0x30, &v, &n)) return false;
  if (p != end) {
    // If multi-binding SET is added, reserve the reply, stage the writes,
    // and roll back any changes if applying a binding fails.
    resp->err = 5, resp->bad = 2;  // genErr, only one binding is supported
    return snmp_add(&resp->io, vars.buf, vars.len);
  }
  end = v + n;
  if (!asn1_get_tlv(&v, end, 0x06, &val, &len) ||
      snmp_oid(val, len, oid, sizeof(oid)) == 0 || v == end)
    return false;
  memset(&s, 0, sizeof(s));
  s.m.oid = oid, s.m.type = (enum mg_snmp_type) v[0];
  if (!asn1_get_tlv(&v, end, (uint8_t) s.m.type, &val, &len) || v != end)
    return false;
  s.m.str = mg_str_n((const char *) val, len);
  if (!snmp_add(&resp->io, vars.buf, vars.len)) return false;
  if (!env->write) {
    resp->err = v1 ? 2 : 17;  // noSuchName or notWritable
  } else if (s.m.type != MG_SNMP_STRING) {
    bool integer = s.m.type == MG_SNMP_INTEGER;
    bool uns = s.m.type >= MG_SNMP_COUNTER && s.m.type <= MG_SNMP_TIMETICKS;
    if ((!integer && !uns) || len == 0 || len > (integer ? 4U : 5U) ||
        (!integer && ((val[0] & 0x80) || (len == 5 && val[0] != 0)))) {
      resp->err = 5;  // genErr
    } else {
      s.m.num = val[0] & 0x80 ? -1 : 0;
      while (len-- > 0) s.m.num = s.m.num * 256 + *val++;
    }
  }
  if (resp->err == 0) {
    mg_call(c, MG_EV_SNMP_SET, &s);
    if (s.type == MG_SNMP_NONE || mg_snmp_cmp(s.oid, oid) != 0)
      resp->err = v1 ? 2 : 17;  // noSuchName or notWritable
  }
  if (resp->err != 0) resp->bad = 1;
  return true;
}
#endif

// GET and GETNEXT are handled as GETBULK without repeaters
static bool snmp_process(struct mg_connection *c,
                         const struct snmp_envelope *env,
                         const struct snmp_req *req, struct snmp_resp *resp,
                         size_t room) {
  struct mg_iobuf *io = &resp->io, str = {NULL, 0, 0, 32};
  const uint8_t *p = (const uint8_t *) req->vars.buf, *end = p + req->vars.len;
  const uint8_t *q, *v, *e, *o;
  char *oids = NULL;  // Request OIDs, dotted, 64 bytes each
  size_t i, n, on, nv = 0, nr;
  uint32_t r, mr = req->mr;
  uint8_t version = env->version, pdu = req->pdu;
  bool ok = false;
#if MG_ENABLE_SNMP_SET
  if (pdu == 0xa3) return snmp_set(c, env, req->vars, resp, room);
#endif

  for (q = p; q < end; nv++) {
    if (!asn1_get_tlv(&q, end, 0x30, &v, &n)) goto done;
  }
  if (nv > (size_t) -1 / 64) goto done;
  if (nv > 0 && (oids = (char *) mg_calloc(nv, 64)) == NULL) goto done;
  for (q = p, i = 0; i < nv; i++) {
    if (!asn1_get_tlv(&q, end, 0x30, &v, &n)) goto done;
    e = v + n;
    if (!asn1_get_tlv(&v, e, 0x06, &o, &on)) goto done;
    if (snmp_oid(o, on, oids + i * 64, 64) == 0) goto done;
    if (v == e || !asn1_get_tlv(&v, e, v[0], &o, &on) || v != e) goto done;
  }

  nr = req->nr < nv ? (size_t) req->nr : nv;
  if (pdu != 0xa5) nr = nv, mr = 0;
  for (i = 0; i < nr; i++) {
    int found = snmp_var(c, io, &str, oids + i * 64, pdu != 0xa0, version);
    if (found < 0 || io->len > room) {
      // TODO(): Keep the fitting prefix for GETBULK non-repeaters too.
      io->len = 0, resp->err = 1, resp->bad = 0;  // tooBig
      break;
    }
    if (found == 0 && version == 0 && resp->bad == 0)
      resp->bad = i + 1, resp->err = 2;  // v1: noSuchName
  }
  for (r = 0; r < mr && resp->err == 0; r++) {
    bool more = false;
    for (i = nr; i < nv; i++) {
      size_t len = io->len;
      int found = snmp_var(c, io, &str, oids + i * 64, true, version);
      if (found > 0) more = true;
      if (found < 0 || io->len > room) {
        io->len = len, more = false;  // Does not fit: drop it and stop
        break;
      }
    }
    if (!more) break;  // All repeaters are past the end of the MIB
  }
  ok = true;
done:
  if (oids != NULL) mg_free(oids);
  mg_iobuf_free(&str);
  return ok;
}

static bool snmp_encode(const struct snmp_req *req, struct snmp_resp *resp) {
  uint8_t *hdr;
  size_t n = 4 + req->id.len, ofs[] = {0, 0};
  // Reserve space for the complete request ID TLV, including its BER length.
  if (mg_iobuf_add(&resp->io, 0, NULL, n + 10) != n + 10) return false;
  hdr = resp->io.buf;
  hdr[0] = 0xa2, hdr[1] = 0x82;
  memcpy(hdr + 4, req->id.buf, req->id.len);
  memcpy(hdr + n, "\x02\x01\x00\x02\x01\x00\x30\x82\x00\x00", 10);
  hdr[n + 2] = (uint8_t) resp->err;
  hdr[n + 5] = (uint8_t) (resp->bad < 128 ? resp->bad : 0);
  ofs[1] = n + 6;
  snmp_len(&resp->io, ofs, 2);
  return true;
}

static bool snmp_version_encode(const struct snmp_envelope *env,
                                struct mg_iobuf *io) {
  uint8_t hdr[11] = {0x30, 0x82, 0, 0, 0x02, 1, 0, 0x04, 0x82, 0, 0};
  size_t len = env->community.len, ofs = 0;
  // TODO(): For v3, protect the response using the context resolved on receive.
  hdr[6] = env->version, hdr[9] = (uint8_t) (len >> 8), hdr[10] = (uint8_t) len;
  if (mg_iobuf_add(io, 0, env->community.buf, len) != len ||
      mg_iobuf_add(io, 0, hdr, sizeof(hdr)) != sizeof(hdr))
    return false;
  snmp_len(io, &ofs, 1);
  return true;
}

static void snmp_cb(struct mg_connection *c, int ev, void *ev_data) {
  struct snmp_envelope env;
  struct snmp_req req;
  struct snmp_resp resp;
  struct mg_str body;
  size_t head;
  (void) ev_data;
  if (ev != MG_EV_READ || c->recv.len == 0) return;
  memset(&req, 0, sizeof(req));
  memset(&resp, 0, sizeof(resp));
  resp.io.align = 64;
  if (snmp_version_decode(mg_str_n((char *) c->recv.buf, c->recv.len), &env,
                          &body) &&
      snmp_decode(body, env.version, &req)) {
    head = 25 + env.community.len + req.id.len;  // Envelope and PDU headers
    if (head <= MGI_SNMP_MAX &&
        snmp_process(c, &env, &req, &resp, MGI_SNMP_MAX - head) &&
        snmp_encode(&req, &resp) && snmp_version_encode(&env, &resp.io))
      mg_send(c, resp.io.buf, resp.io.len);
  }
  mg_iobuf_free(&resp.io);
  mg_iobuf_del(&c->recv, 0, c->recv.len);
}

struct mg_connection *mg_snmp_listen(struct mg_mgr *mgr, const char *url,
                                     mg_event_handler_t fn, void *fn_data) {
  struct mg_connection *c;
  if (mg_str(MG_SNMP_COMMUNITY).len == 0 &&
      (!MG_ENABLE_SNMP_SET || mg_str(MG_SNMP_WRITE_COMMUNITY).len == 0)) {
    MG_ERROR(("SNMP community is not configured"));
    return NULL;
  }
  c = mg_listen(mgr, url, fn, fn_data);
  if (c != NULL) c->pfn = snmp_cb;
  return c;
}

// Parses a BER element at *p with the given tag.
// Sets *v and *n to its value and moves *p past it. Returns false on error
// TODO(): Share the length decoder with mg_der_to_tlv() in tls_builtin.c
// through asn1.[ch] once the shared API is defined.
static bool asn1_get_tlv(const uint8_t **p, const uint8_t *end, uint8_t tag,
                         const uint8_t **v, size_t *n) {
  const uint8_t *s = *p, *value;
  size_t size = (size_t) (end - s);
  uint32_t len;
  if (size < 2 || s[0] != tag || tag == 0 || (tag & 0x1f) == 0x1f) return false;
  len = s[1];
  value = s + 2;
  if (len > 0x7f) {  // Long-form length, as in mg_der_to_tlv()
    uint32_t i, nlen = len - 0x80;
    if (nlen == 0 || nlen > 4 || size < (2 + nlen)) return false;
    len = 0;
    for (i = 0; i < nlen; i++) len = (len << 8) | s[2 + i];
    value += nlen;
  }
  if (len > size - (size_t) (value - s)) return false;
  *v = value, *n = (size_t) len, *p = value + *n;
  return true;
}

// Encodes an integer TLV in minimal two's complement form
static size_t asn1_put_int(uint8_t buf[10], uint8_t tag, int64_t v) {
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
  return (size_t) i;
}

// If first is supplied, read the folded first pair of arcs, X.690 8.19.
static bool asn1_get_oid_arc(const uint8_t **p, const uint8_t *end,
                             uint64_t *arc, uint64_t *first) {
  const uint8_t *s = *p;
  uint64_t v = 0;
  if (s == end || *s == 0x80) return false;
  while (s < end) {
    uint8_t b = *s++;
    if (v > (~(uint64_t) 0 >> 7)) return false;
    v = (v << 7) | (b & 0x7f);
    if (!(b & 0x80)) {
      if (first != NULL) {
        *first = v < 80 ? (unsigned) v / 40 : 2;
        v -= *first * 40;
      }
      *arc = v, *p = s;
      return true;
    }
  }
  return false;
}

// If first is supplied, fold it with arc, X.690 8.19.
// The caller supplies valid arcs and reserves space for the encoding.
static size_t asn1_put_oid_arc(uint8_t *buf, uint64_t arc,
                               const uint64_t *first) {
  uint64_t v;
  size_t i, n = 1;
  if (first != NULL) arc += *first * 40;
  for (v = arc; (v >>= 7) != 0;) n++;
  for (i = n; i > 0; i--, arc >>= 7) {
    buf[i - 1] = (uint8_t) ((arc & 0x7f) | (i == n ? 0 : 0x80));
  }
  return n;
}
