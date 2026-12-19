// Add-on content (DLC) for Pokémon Legends: Z-A: the Mega Dimension marker the installer unpacked (aoc.c).
#pragma once
#include "ipc.h"

void aoc_init(void);                                                          // rt_boot: guards, after config
int aoc_present(void);                                                        // the Mega Dimension folder is in place
void aoc_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs);       // aoc:u, nn::aoc::detail::IAddOnContentManager
