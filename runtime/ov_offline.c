// Offline answers for the nn:: services that Pokémon Legends: Z-A reaches and TotK does not (time zone, account
// network service, nifm, album, web, ec, nsd, bcat delivery cache; the add-on content mount is in aoc.c). The host is a console with no
// network and no Nintendo Account, so each call answers as such a console would; nothing
// here talks to a Horizon service. Each name is from main's import list (imports-nn.txt).
//
// Results are nn::Result values: module | description << 9. Failure values the game only tests for "not success" are
// marked (guess) where the exact description was not checked against a console.
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "ov_gift.h"

#define R_FS_TARGET_NOT_FOUND (2u | 1002u << 9)        // nn::fs ResultTargetNotFound
#define R_ACCOUNT_NO_NETWORK_ACCOUNT (124u | 3u << 9)  // (guess) no linked Nintendo Account
#define R_NIFM_NOT_CONNECTED (110u | 1u << 9)          // (guess) no network connection
#define R_BCAT_NOT_FOUND (122u | 20u << 9)             // (guess) delivery cache entry missing
#define R_WEB_UNAVAILABLE (155u | 1u << 9)             // (guess) web applet unavailable

static void once_log(volatile int32_t *flag, const char *msg) {
    if (__atomic_exchange_n(flag, 1, __ATOMIC_RELAXED) == 0) rt_log("%s", msg);
}
// ZA_GIFT_TRACE=1 logs every network-service gate Mystery Gift can hit, with the caller's return address, so one run of the
// Mystery Gift menu shows which gate stops it (the answers themselves are unchanged). Default off.
static int gift_trace(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("ZA_GIFT_TRACE"); on = e && *e && *e != '0'; }
    return on;
}
#define GIFT_TRACE(c, name) do { if (gift_trace()) rt_log("gift-trace: %s called from %#llx", name, (unsigned long long)(c)->x[30]); } while (0)
static void ov_ok(Cpu *c) { ret_x(c, 0); }
static void ov_void(Cpu *c) { (void)c; }

// ==== time. Result LoadTimeZoneRule(TimeZoneRule *, const LocationName &): the rule (0x4000 bytes) is left empty, which
// reads as UTC; no tz database is shipped. Result GetDeviceLocationName(LocationName *) (char[0x24]): "UTC".
static void ov_load_tz_rule(Cpu *c) {
    static volatile int32_t logged;
    void *rule = arg_p(c, 0);
    if (!rule) rt_fatal("nn::time::LoadTimeZoneRule: null rule");
    memset(rule, 0, 0x4000);
    once_log(&logged, "time: time zone rules are not shipped; local time is UTC for rule conversions");
    ret_x(c, 0);
}
static void ov_device_location(Cpu *c) {
    char *name = arg_p(c, 0);
    if (!name) rt_fatal("nn::time::GetDeviceLocationName: null output");
    memset(name, 0, 0x24);
    memcpy(name, "UTC", 3);
    ret_x(c, 0);
}

// ==== account: no Nintendo Account is linked (IsNetworkServiceAccountAvailable already answers false), so each
// network-service call fails with a result the game treats as "not available".
static void ov_nsa_fail(Cpu *c) { GIFT_TRACE(c, "account network-service call (fails)"); ret_x(c, R_ACCOUNT_NO_NETWORK_ACCOUNT); }
// Mystery Gift (ZA_MYSTERY_GIFT=1, ov_gift.c): the account answers as a linked one; anything else is as above.
static void ov_nsa_get_id(Cpu *c) { if (za_gift_on()) gift_nsa_get_id(c); else ov_nsa_fail(c); }
static void ov_nsa_async(Cpu *c) { if (za_gift_on()) gift_nsa_async(c); else ov_nsa_fail(c); }
static void ov_nsa_ok(Cpu *c) { if (za_gift_on()) ret_x(c, 0); else ov_nsa_fail(c); }
// Result LoadNetworkServiceAccountIdTokenCache(size_t *outSize, char *buf, size_t n, const UserHandle &)
static void ov_nsa_token_cache(Cpu *c) {
    uint64_t *size = arg_p(c, 0);
    if (za_gift_on()) { gift_nsa_token_cache(c); return; }
    GIFT_TRACE(c, "account LoadNetworkServiceAccountIdTokenCache (fails)");
    if (size) *size = 0;
    ret_x(c, R_ACCOUNT_NO_NETWORK_ACCOUNT);
}

// ==== nifm: offline.
static void ov_nifm_fail(Cpu *c) { GIFT_TRACE(c, "nifm/bcat-sync call (fails)"); ret_x(c, R_NIFM_NOT_CONNECTED); }

// ==== album: Result SaveCurrentScreenshot(AlbumReportOption): the host's capture goes through the window, not caps.
static void ov_album_save(Cpu *c) {
    static volatile int32_t logged;
    once_log(&logged, "album: SaveCurrentScreenshot ignored (no screenshot is stored)");
    ret_x(c, 0);
}

// ==== web / ec: no web applet and no eShop.
static void ov_web_show(Cpu *c) {
    static volatile int32_t logged;
    once_log(&logged, "web: ShowWebPage declined (no web applet)");
    ret_x(c, R_WEB_UNAVAILABLE);
}
static void ov_ec_shop(Cpu *c) {
    static volatile int32_t logged;
    once_log(&logged, "ec: ShowShopAddOnContentList ignored (no eShop)");
    ret_x(c, 0);
}

// ==== nsd: Result GetEnvironmentIdentifier(EnvironmentIdentifier *) (char[8]): the retail environment "lp1".
// Result ResolveEx(Fqdn *out, const Fqdn &in) (char[0x100]): no rewriting, the name resolves to itself.
static void ov_nsd_env(Cpu *c) {
    char *id = arg_p(c, 0);
    if (!id) rt_fatal("nn::nsd::GetEnvironmentIdentifier: null output");
    memset(id, 0, 8);
    memcpy(id, "lp1", 3);
    ret_x(c, 0);
}
static void ov_nsd_resolve(Cpu *c) {
    char *out = arg_p(c, 0);
    const char *in = arg_p(c, 1);
    if (!out || !in) rt_fatal("nn::nsd::ResolveEx: null argument");
    if (out != in) {
        memset(out, 0, 0x100);
        size_t n = strnlen(in, 0xff);
        memcpy(out, in, n);
    }
    ret_x(c, 0);
}

// ==== fs add-on content (MountAddOnContent, QueryMountAddOnContentCacheSize): aoc.c

// ==== bcat delivery cache: never synced. The storage mounts and is empty; a directory or file named by the game is
// not found. Sync requests succeed and finish at once with no content.
// Result EnumerateDeliveryCacheDirectory(int *outCount, DirectoryName *, int capacity)
static void ov_bcat_enum(Cpu *c) {
    if (za_gift_on()) { gift_bcat_enum(c); return; }
    int32_t *n = arg_p(c, 0);
    if (n) *n = 0;
    ret_x(c, 0);
}
// Result DeliveryCacheDirectory::Read(int *outCount, DeliveryCacheDirectoryEntry *, int capacity)
static void ov_bcat_dir_read(Cpu *c) {
    if (za_gift_on()) { gift_bcat_dir_read(c); return; }
    int32_t *n = arg_p(c, 1);
    if (n) *n = 0;
    ret_x(c, 0);
}
static void ov_bcat_not_found(Cpu *c);
static void ov_bcat_dir_open_str(Cpu *c) { if (za_gift_on()) gift_bcat_dir_open_str(c); else ov_bcat_not_found(c); }
static void ov_bcat_dir_open_name(Cpu *c) { if (za_gift_on()) gift_bcat_dir_open_name(c); else ov_bcat_not_found(c); }
static void ov_bcat_file_open(Cpu *c) { if (za_gift_on()) gift_bcat_file_open(c); else ov_bcat_not_found(c); }
static void ov_bcat_file_read(Cpu *c) { if (za_gift_on()) gift_bcat_file_read(c); else ov_bcat_not_found(c); }
static void ov_bcat_dir_close(Cpu *c) { if (za_gift_on()) gift_bcat_dir_close(c); }
static void ov_bcat_file_close(Cpu *c) { if (za_gift_on()) gift_bcat_file_close(c); }
static void ov_bcat_sync(Cpu *c) { if (za_gift_on()) gift_bcat_sync(c); else ov_nifm_fail(c); }
static void ov_bcat_not_found(Cpu *c) { GIFT_TRACE(c, "bcat Open/Read (not found)"); ret_x(c, R_BCAT_NOT_FOUND); }
static void ov_bcat_zero(Cpu *c) { if (za_gift_on()) { gift_bcat_file_size(c); return; } ret_x(c, 0); }   // DeliveryCacheFile::GetSize() -> int64 0

HOST_OVERRIDE("_ZN2nn4time16LoadTimeZoneRuleEPNS0_12TimeZoneRuleERKNS0_12LocationNameE", ov_load_tz_rule);
HOST_OVERRIDE("_ZN2nn4time21GetDeviceLocationNameEPNS0_12LocationNameE", ov_device_location);
HOST_OVERRIDE("_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE", ov_nsa_get_id);
HOST_OVERRIDE("_ZN2nn7account34LoadNetworkServiceLicenseInfoAsyncEPNS0_37AsyncNetworkServiceLicenseInfoContextERKNS0_10UserHandleE", ov_nsa_async);
HOST_OVERRIDE("_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", ov_nsa_ok);
HOST_OVERRIDE("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE", ov_nsa_token_cache);
HOST_OVERRIDE("_ZN2nn7account40ShowLicenseRequirementsForNetworkServiceERKNS0_10UserHandleE", ov_nsa_ok);
HOST_OVERRIDE("_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE", ov_nsa_async);
static void ov_nifm_ip(Cpu *c) { if (za_gift_on()) gift_ip_config(c); else ov_nifm_fail(c); }
HOST_OVERRIDE("_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", ov_nifm_ip);
HOST_OVERRIDE("_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", ov_nifm_fail);
// Result HandleNetworkRequestErrorResult(): the error applet would explain the failed request; the request stays failed.
HOST_OVERRIDE("_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", ov_nifm_fail);
HOST_OVERRIDE("_ZN2nn5album21SaveCurrentScreenshotENS0_17AlbumReportOptionE", ov_album_save);
HOST_OVERRIDE("_ZN2nn3web11ShowWebPageEPNS0_18WebPageReturnValueERKNS0_14ShowWebPageArgE", ov_web_show);
HOST_OVERRIDE("_ZN2nn2ec24ShowShopAddOnContentListERKNS_7account10UserHandleE", ov_ec_shop);
HOST_OVERRIDE("_ZN2nn3nsd24GetEnvironmentIdentifierEPNS0_21EnvironmentIdentifierE", ov_nsd_env);
HOST_OVERRIDE("_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_", ov_nsd_resolve);
HOST_OVERRIDE("_ZN2nn4bcat25MountDeliveryCacheStorageEv", ov_ok);
HOST_OVERRIDE("_ZN2nn4bcat27UnmountDeliveryCacheStorageEv", ov_void);
HOST_OVERRIDE("_ZN2nn4bcat31EnumerateDeliveryCacheDirectoryEPiPNS0_13DirectoryNameEi", ov_bcat_enum);
// Result RequestSyncDeliveryCache(DeliveryCacheProgress *): an offline console cannot sync, so the request fails at once
// instead of leaving a progress object that never reaches Done (its status is read inline, so a successful request with a
// no-op Update could be waited on forever).
HOST_OVERRIDE("_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressE", ov_bcat_sync);
HOST_OVERRIDE("_ZN2nn4bcat21DeliveryCacheProgress6UpdateEv", ov_void);
HOST_OVERRIDE("_ZN2nn4bcat22DeliveryCacheDirectory4OpenEPKc", ov_bcat_dir_open_str);
HOST_OVERRIDE("_ZN2nn4bcat22DeliveryCacheDirectory4OpenERKNS0_13DirectoryNameE", ov_bcat_dir_open_name);
HOST_OVERRIDE("_ZN2nn4bcat22DeliveryCacheDirectory4ReadEPiPNS0_27DeliveryCacheDirectoryEntryEi", ov_bcat_dir_read);
HOST_OVERRIDE("_ZN2nn4bcat22DeliveryCacheDirectory5CloseEv", ov_bcat_dir_close);
HOST_OVERRIDE("_ZN2nn4bcat17DeliveryCacheFile4OpenEPKc", ov_bcat_file_open);
HOST_OVERRIDE("_ZN2nn4bcat17DeliveryCacheFile4ReadEPmlPvm", ov_bcat_file_read);
HOST_OVERRIDE("_ZN2nn4bcat17DeliveryCacheFile5CloseEv", ov_bcat_file_close);
HOST_OVERRIDE("_ZN2nn4bcat17DeliveryCacheFile7GetSizeEv", ov_bcat_zero);

// ==== settings: Get/SetFullKeyGenericPadMap (key remapping of the full-key controller). The host maps its pad itself, so
// the setter is accepted and ignored. The getter leaves the caller's map untouched (its size is not known here) and
// reports success; the game pre-fills its map, so it keeps the default layout.
static void ov_settings_padmap(Cpu *c) {
    static volatile int32_t logged;
    once_log(&logged, "settings: FullKeyGenericPadMap get/set ignored (the host maps the pad itself)");
    ret_x(c, 0);
}
HOST_OVERRIDE("_ZN2nn8settings23GetFullKeyGenericPadMapEPNS0_20FullKeyGenericPadMapENS0_12FullKeyIndexE", ov_settings_padmap);
HOST_OVERRIDE("_ZN2nn8settings23SetFullKeyGenericPadMapERKNS0_20FullKeyGenericPadMapENS0_12FullKeyIndexE", ov_settings_padmap);

// ==== ldn: no local wireless. The calls would go to the "ldn:u" service, which the host does not have (the first one,
// Initialize from the local trade menu, ended the game). The state stays None and every call fails, so the game takes
// its own communication error path. MakeBroadcastAddress is plain arithmetic in the sdk and is left alone.
#define R_LDN_DISABLED RT_RESULT(203, 22)   // (guess) wireless communication is disabled
static void ov_ldn_zero(Cpu *c) { ret_x(c, 0); }   // GetState: None; GetDisconnectReason: none
static void ov_ldn_fail(Cpu *c) { ret_x(c, R_LDN_DISABLED); }
static void ov_ldn_init(Cpu *c) {
    static volatile int32_t logged;
    once_log(&logged, "ldn: local communication is not available");
    ret_x(c, R_LDN_DISABLED);
}
HOST_OVERRIDE("_ZN2nn3ldn10DisconnectEv", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn10InitializeEv", ov_ldn_init);
HOST_OVERRIDE("_ZN2nn3ldn11OpenStationEv", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn11ScanPrivateEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn12CloseStationEv", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn14DestroyNetworkEv", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn15OpenAccessPointEv", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn16CloseAccessPointEv", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn16SetAdvertiseDataEPKvm", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn19GetDisconnectReasonEv", ov_ldn_zero);
HOST_OVERRIDE("_ZN2nn3ldn20AddAcceptFilterEntryENS0_10MacAddressE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn6RejectENS0_11Ipv4AddressE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE", ov_ldn_fail);
HOST_OVERRIDE("_ZN2nn3ldn8FinalizeEv", ov_void);
HOST_OVERRIDE("_ZN2nn3ldn8GetStateEv", ov_ldn_zero);
