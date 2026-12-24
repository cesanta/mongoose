// Cloud connector API to https://mdash.net - device management cloud

#pragma once

#include "net.h"

#ifndef MG_MDASH_URL
#define MG_MDASH_URL "wss://mdash.net/api/v2/rpc"
#endif

#ifndef MG_MDASH_KEY
#define MG_MDASH_KEY ""
#endif

#ifndef MG_ENABLE_MDASH
#define MG_ENABLE_MDASH 0
#endif

// Connection to mDash, NULL if there is none. It is set before the WebSocket
// handshake is done, so check mg_mdash_conn->is_websocket before sending
extern struct mg_connection *mg_mdash_conn;

void mg_mdash_init(struct mg_mgr *);
void mg_mdash_poll(struct mg_mgr *);
void mg_mdash_free(struct mg_mgr *);
