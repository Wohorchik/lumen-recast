// Mystery Gift offline (ZA_MYSTERY_GIFT=1): see ov_gift.c. The overrides of ov_offline.c and ov_system.c that the
// feature changes call these when za_gift_on() is true; with it off every one keeps its offline answer.
#pragma once
#include "host.h"

int za_gift_on(void);                       // ZA_MYSTERY_GIFT=1 (default off); after cfg_init
void gift_init(void);                       // the login hook; between cfg_init and hostfn_seal

// nn::bcat over <profile>/mystery_gift/bcat/<directory>/<file>
void gift_bcat_enum(Cpu *c);                // EnumerateDeliveryCacheDirectory(int *, DirectoryName *, int)
void gift_bcat_sync(Cpu *c);                // RequestSyncDeliveryCache(DeliveryCacheProgress *)
void gift_bcat_dir_open_name(Cpu *c);       // DeliveryCacheDirectory::Open(const DirectoryName &)
void gift_bcat_dir_open_str(Cpu *c);        // DeliveryCacheDirectory::Open(const char *)
void gift_bcat_dir_read(Cpu *c);            // DeliveryCacheDirectory::Read(int *, Entry *, int)
void gift_bcat_dir_close(Cpu *c);
void gift_bcat_file_open(Cpu *c);           // DeliveryCacheFile::Open(const char *"dir:/file")
void gift_bcat_file_read(Cpu *c);           // DeliveryCacheFile::Read(size_t *, int64_t offset, void *, size_t)
void gift_bcat_file_size(Cpu *c);
void gift_bcat_file_close(Cpu *c);

// "online" answers of account and nifm
void gift_nsa_get_id(Cpu *c);               // GetNetworkServiceAccountId(NetworkServiceAccountId *, const UserHandle &)
void gift_nsa_token_cache(Cpu *c);          // LoadNetworkServiceAccountIdTokenCache(size_t *, char *, size_t, const UserHandle &)
void gift_nsa_async(Cpu *c);                // an Ensure.../Load...Async(context *, const UserHandle &): a context already done
void gift_ip_config(Cpu *c);                // nifm::GetCurrentIpConfigInfo(in_addr x5)
