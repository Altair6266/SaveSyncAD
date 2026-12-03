// SPDX-License-Identifier: GPL-3.0-or-later
#include "transport.h"
#include <stdlib.h>

/* Generic: close, then free the context and the transport itself. */
void sx_transport_free(sx_transport *t)
{
    if (!t) return;
    if (t->close) t->close(t);
    free(t->ctx);
    free(t);
}
