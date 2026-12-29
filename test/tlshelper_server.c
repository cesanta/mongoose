#include <signal.h>

#include "mongoose.c"

static volatile int s_signo;
static const char *s_root_dir = ".";
static const char *s_listening_addr = "https://0.0.0.0:8443";
static struct mg_str s_crt, s_key;

static void signal_handler(int signo) {
  s_signo = signo;
}

static void cb(struct mg_connection *c, int ev, void *ev_data) {
  if (ev == MG_EV_ACCEPT) {
    struct mg_tls_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.cert = s_crt;
    opts.key = s_key;
    mg_tls_init(c, &opts);
#ifdef MULTIREC_INTEROP
  } else if (ev == MG_EV_WRITE) {
    MG_INFO(("%lu wrote %ld plaintext bytes", c->id, *(long *) ev_data));
#endif
  } else if (ev == MG_EV_HTTP_MSG) {
    struct mg_http_message *hm = (struct mg_http_message *) ev_data;
    struct mg_http_serve_opts opts;
#ifdef MULTIREC_INTEROP
    MG_INFO(("%lu %.*s %.*s", c->id, (int) hm->method.len, hm->method.buf,
             (int) hm->uri.len, hm->uri.buf));
#endif
    memset(&opts, 0, sizeof(opts));
    opts.root_dir = s_root_dir;
    if (mg_match(hm->uri, mg_str("/thefile"), NULL)) {
      mg_http_serve_file(c, hm, "Makefile", &opts);
      c->is_draining = 1;
    } else if (mg_match(hm->uri, mg_str("/thefi"), NULL)) {
      char path[256];
      struct mg_str body;
      mg_snprintf(path, sizeof(path), "%s/Makefile", s_root_dir);
      body = mg_file_read(&mg_fs_posix, path);
      if (body.buf != NULL) {
        struct tls_data *tls = (struct tls_data *) c->tls;
        size_t i;
        size_t len = body.len < 4096 ? body.len : 4096;
        mg_printf(c, "HTTP/1.0 200 OK\r\nContent-Length: %lu\r\n\r\n%.*s",
                  (unsigned long) body.len, (int) len, body.buf);
        mg_free((void *) body.buf);
        for (i = 0; i < 4; i++) {
          if (!mg_tls_encrypt(c, c->send.buf + i * MG_TLS_RECORD_SIZE,
                              MG_TLS_RECORD_SIZE, MG_TLS_APP_DATA)) {
            mg_error(c, "TLS encryption failed");
            return;
          }
        }
        c->send.len = 0;
        // Leave three complete records and half of the fourth on the wire.
        tls->send.len -= (MG_TLS_RECORD_SIZE + 17) / 2;
        c->is_draining = 1;
      } else {
        c->is_closing = 1;
      }
    }
  }
  (void) ev_data;
}

int main(int argc, char *argv[]) {
  struct mg_mgr mgr;
  struct mg_connection *c;
  int i;

  for (i = 1; i < argc; i++) {
    if (strcmp(argv[i], "-d") == 0) {
      s_root_dir = argv[++i];
    } else if (strcmp(argv[i], "-l") == 0) {
      s_listening_addr = argv[++i];
    }
  }
  s_crt = mg_file_read(&mg_fs_posix, "certs/server.crt");
  s_key = mg_file_read(&mg_fs_posix, "certs/server.key");
  if (s_crt.len == 0 || s_key.len == 0) return EXIT_FAILURE;
  signal(SIGINT, signal_handler);
  signal(SIGTERM, signal_handler);
  mg_mgr_init(&mgr);
  c = mg_http_listen(&mgr, s_listening_addr, cb, NULL);
  if (c == NULL) return EXIT_FAILURE;
  while (s_signo == 0) mg_mgr_poll(&mgr, 1000);
  mg_mgr_free(&mgr);
  mg_free((void *) s_crt.buf);
  mg_free((void *) s_key.buf);
  return EXIT_SUCCESS;
}
