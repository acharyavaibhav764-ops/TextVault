#ifndef TEXTVAULT_SERVER_H
#define TEXTVAULT_SERVER_H

#include "engine.h"
#include "types.h"
#include <stdint.h>

typedef struct TvServer TvServer;

TvStatus tv_server_start(TvServer **out, Engine *engine, uint16_t port);
void tv_server_stop(TvServer *srv);

#endif /* TEXTVAULT_SERVER_H */

