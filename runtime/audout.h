// audout:u (nn::audio AudioOut) and csrng (nn::crypto random bytes): the two services Pokemon Legends: Z-A uses that
// Tears of the Kingdom never did. Both are looked up by name through sm: (ipc.c services[]).
#pragma once
#include "ipc.h"

void audout_manager_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs);   // audout:u, IAudioOutManager
void csrng_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs);            // csrng, nn::csrng::detail::IRandomGenerator
