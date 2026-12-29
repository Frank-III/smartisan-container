#pragma once
#include <aidl/android/net/BnNetd.h>
#include <aidl/android/net/BnDnsResolver.h>
#include <aidl/android/os/BnStoraged.h>

namespace smt_hal {

class SmtStoraged : public ::aidl::android::os::BnStoraged {
  public:
    ::ndk::ScopedAStatus onUserStarted(int32_t) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus onUserStopped(int32_t) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus getRecentPerf(int32_t* ret) override { if (ret) *ret = 100; return ::ndk::ScopedAStatus::ok(); }
};

class SmtNetd : public ::aidl::android::net::BnNetd {
  public:
    ::ndk::ScopedAStatus isAlive(bool* _aidl_return) override { if (_aidl_return) *_aidl_return = true; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus firewallReplaceUidChain(const std::string& in_chainName, bool in_isAllowlist, const std::vector<int32_t>& in_uids, bool* _aidl_return) override { if (_aidl_return) *_aidl_return = false; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthEnableDataSaver(bool in_enable, bool* _aidl_return) override { if (_aidl_return) *_aidl_return = false; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkCreatePhysical(int32_t in_netId, int32_t in_permission) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkCreateVpn(int32_t in_netId, bool in_secure) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkDestroy(int32_t in_netId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkAddInterface(int32_t in_netId, const std::string& in_iface) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkRemoveInterface(int32_t in_netId, const std::string& in_iface) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkAddUidRanges(int32_t in_netId, const std::vector<::aidl::android::net::UidRangeParcel>& in_uidRanges) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkRemoveUidRanges(int32_t in_netId, const std::vector<::aidl::android::net::UidRangeParcel>& in_uidRanges) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkRejectNonSecureVpn(bool in_add, const std::vector<::aidl::android::net::UidRangeParcel>& in_uidRanges) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus socketDestroy(const std::vector<::aidl::android::net::UidRangeParcel>& in_uidRanges, const std::vector<int32_t>& in_exemptUids) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherApplyDnsInterfaces(bool* _aidl_return) override { if (_aidl_return) *_aidl_return = false; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherGetStats(std::vector<::aidl::android::net::TetherStatsParcel>* _aidl_return) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceAddAddress(const std::string& in_ifName, const std::string& in_addrString, int32_t in_prefixLength) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceDelAddress(const std::string& in_ifName, const std::string& in_addrString, int32_t in_prefixLength) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus getProcSysNet(int32_t in_ipversion, int32_t in_which, const std::string& in_ifname, const std::string& in_parameter, std::string* _aidl_return) override { if (_aidl_return) *_aidl_return = ""; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setProcSysNet(int32_t in_ipversion, int32_t in_which, const std::string& in_ifname, const std::string& in_parameter, const std::string& in_value) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecSetEncapSocketOwner(const ::ndk::ScopedFileDescriptor& in_socket, int32_t in_newUid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecAllocateSpi(int32_t in_transformId, const std::string& in_sourceAddress, const std::string& in_destinationAddress, int32_t in_spi, int32_t* _aidl_return) override { if (_aidl_return) *_aidl_return = 0; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecAddSecurityAssociation(int32_t in_transformId, int32_t in_mode, const std::string& in_sourceAddress, const std::string& in_destinationAddress, int32_t in_underlyingNetId, int32_t in_spi, int32_t in_markValue, int32_t in_markMask, const std::string& in_authAlgo, const std::vector<uint8_t>& in_authKey, int32_t in_authTruncBits, const std::string& in_cryptAlgo, const std::vector<uint8_t>& in_cryptKey, int32_t in_cryptTruncBits, const std::string& in_aeadAlgo, const std::vector<uint8_t>& in_aeadKey, int32_t in_aeadIcvBits, int32_t in_encapType, int32_t in_encapLocalPort, int32_t in_encapRemotePort, int32_t in_interfaceId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecDeleteSecurityAssociation(int32_t in_transformId, const std::string& in_sourceAddress, const std::string& in_destinationAddress, int32_t in_spi, int32_t in_markValue, int32_t in_markMask, int32_t in_interfaceId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecApplyTransportModeTransform(const ::ndk::ScopedFileDescriptor& in_socket, int32_t in_transformId, int32_t in_direction, const std::string& in_sourceAddress, const std::string& in_destinationAddress, int32_t in_spi) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecRemoveTransportModeTransform(const ::ndk::ScopedFileDescriptor& in_socket) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecAddSecurityPolicy(int32_t in_transformId, int32_t in_selAddrFamily, int32_t in_direction, const std::string& in_tmplSrcAddress, const std::string& in_tmplDstAddress, int32_t in_spi, int32_t in_markValue, int32_t in_markMask, int32_t in_interfaceId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecUpdateSecurityPolicy(int32_t in_transformId, int32_t in_selAddrFamily, int32_t in_direction, const std::string& in_tmplSrcAddress, const std::string& in_tmplDstAddress, int32_t in_spi, int32_t in_markValue, int32_t in_markMask, int32_t in_interfaceId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecDeleteSecurityPolicy(int32_t in_transformId, int32_t in_selAddrFamily, int32_t in_direction, int32_t in_markValue, int32_t in_markMask, int32_t in_interfaceId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecAddTunnelInterface(const std::string& in_deviceName, const std::string& in_localAddress, const std::string& in_remoteAddress, int32_t in_iKey, int32_t in_oKey, int32_t in_interfaceId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecUpdateTunnelInterface(const std::string& in_deviceName, const std::string& in_localAddress, const std::string& in_remoteAddress, int32_t in_iKey, int32_t in_oKey, int32_t in_interfaceId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecRemoveTunnelInterface(const std::string& in_deviceName) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus wakeupAddInterface(const std::string& in_ifName, const std::string& in_prefix, int32_t in_mark, int32_t in_mask) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus wakeupDelInterface(const std::string& in_ifName, const std::string& in_prefix, int32_t in_mark, int32_t in_mask) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setIPv6AddrGenMode(const std::string& in_ifName, int32_t in_mode) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus idletimerAddInterface(const std::string& in_ifName, int32_t in_timeout, const std::string& in_classLabel) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus idletimerRemoveInterface(const std::string& in_ifName, int32_t in_timeout, const std::string& in_classLabel) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus strictUidCleartextPenalty(int32_t in_uid, int32_t in_policyPenalty) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus clatdStart(const std::string& in_ifName, const std::string& in_nat64Prefix, std::string* _aidl_return) override { if (_aidl_return) *_aidl_return = ""; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus clatdStop(const std::string& in_ifName) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipfwdEnabled(bool* _aidl_return) override { if (_aidl_return) *_aidl_return = false; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipfwdGetRequesterList(std::vector<std::string>* _aidl_return) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipfwdEnableForwarding(const std::string& in_requester) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipfwdDisableForwarding(const std::string& in_requester) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipfwdAddInterfaceForward(const std::string& in_fromIface, const std::string& in_toIface) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipfwdRemoveInterfaceForward(const std::string& in_fromIface, const std::string& in_toIface) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthSetInterfaceQuota(const std::string& in_ifName, int64_t in_bytes) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthRemoveInterfaceQuota(const std::string& in_ifName) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthSetInterfaceAlert(const std::string& in_ifName, int64_t in_bytes) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthRemoveInterfaceAlert(const std::string& in_ifName) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthSetGlobalAlert(int64_t in_bytes) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthAddNaughtyApp(int32_t in_uid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthRemoveNaughtyApp(int32_t in_uid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthAddNiceApp(int32_t in_uid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus bandwidthRemoveNiceApp(int32_t in_uid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherStart(const std::vector<std::string>& in_dhcpRanges) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherStop() override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherIsEnabled(bool* _aidl_return) override { if (_aidl_return) *_aidl_return = false; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherInterfaceAdd(const std::string& in_ifName) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherInterfaceRemove(const std::string& in_ifName) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherInterfaceList(std::vector<std::string>* _aidl_return) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherDnsSet(int32_t in_netId, const std::vector<std::string>& in_dnsAddrs) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherDnsList(std::vector<std::string>* _aidl_return) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkAddRoute(int32_t in_netId, const std::string& in_ifName, const std::string& in_destination, const std::string& in_nextHop) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkRemoveRoute(int32_t in_netId, const std::string& in_ifName, const std::string& in_destination, const std::string& in_nextHop) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkAddLegacyRoute(int32_t in_netId, const std::string& in_ifName, const std::string& in_destination, const std::string& in_nextHop, int32_t in_uid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkRemoveLegacyRoute(int32_t in_netId, const std::string& in_ifName, const std::string& in_destination, const std::string& in_nextHop, int32_t in_uid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkGetDefault(int32_t* _aidl_return) override { if (_aidl_return) *_aidl_return = 0; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkSetDefault(int32_t in_netId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkClearDefault() override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkSetPermissionForNetwork(int32_t in_netId, int32_t in_permission) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkSetPermissionForUser(int32_t in_permission, const std::vector<int32_t>& in_uids) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkClearPermissionForUser(const std::vector<int32_t>& in_uids) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus trafficSetNetPermForUids(int32_t in_permission, const std::vector<int32_t>& in_uids) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkSetProtectAllow(int32_t in_uid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkSetProtectDeny(int32_t in_uid) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkCanProtect(int32_t in_uid, bool* _aidl_return) override { if (_aidl_return) *_aidl_return = false; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus firewallSetFirewallType(int32_t in_firewalltype) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus firewallSetInterfaceRule(const std::string& in_ifName, int32_t in_firewallRule) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus firewallSetUidRule(int32_t in_childChain, int32_t in_uid, int32_t in_firewallRule) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus firewallEnableChildChain(int32_t in_childChain, bool in_enable) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceGetList(std::vector<std::string>* _aidl_return) override { if (_aidl_return) *_aidl_return = {"lo"}; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceGetCfg(const std::string& in_ifName, ::aidl::android::net::InterfaceConfigurationParcel* _aidl_return) override { if (_aidl_return) { _aidl_return->ifName = in_ifName; _aidl_return->hwAddr = "00:00:00:00:00:00"; _aidl_return->ipv4Addr = "127.0.0.1"; _aidl_return->prefixLength = 8; _aidl_return->flags = {"up", "loopback", "running"}; } return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceSetCfg(const ::aidl::android::net::InterfaceConfigurationParcel& in_cfg) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceSetIPv6PrivacyExtensions(const std::string& in_ifName, bool in_enable) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceClearAddrs(const std::string& in_ifName) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceSetEnableIPv6(const std::string& in_ifName, bool in_enable) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus interfaceSetMtu(const std::string& in_ifName, int32_t in_mtu) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherAddForward(const std::string& in_intIface, const std::string& in_extIface) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherRemoveForward(const std::string& in_intIface, const std::string& in_extIface) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setTcpRWmemorySize(const std::string& in_rmemValues, const std::string& in_wmemValues) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus registerUnsolicitedEventListener(const std::shared_ptr<::aidl::android::net::INetdUnsolicitedEventListener>& in_listener) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus firewallAddUidInterfaceRules(const std::string& in_ifName, const std::vector<int32_t>& in_uids) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus firewallRemoveUidInterfaceRules(const std::vector<int32_t>& in_uids) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus trafficSwapActiveStatsMap() override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus getOemNetd(::ndk::SpAIBinder* _aidl_return) override { if (_aidl_return) _aidl_return->set(nullptr); return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherStartWithConfiguration(const ::aidl::android::net::TetherConfigParcel& in_config) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus getFwmarkForNetwork(int32_t in_netId, ::aidl::android::net::MarkMaskParcel* _aidl_return) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkAddRouteParcel(int32_t in_netId, const ::aidl::android::net::RouteInfoParcel& in_routeInfo) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkUpdateRouteParcel(int32_t in_netId, const ::aidl::android::net::RouteInfoParcel& in_routeInfo) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkRemoveRouteParcel(int32_t in_netId, const ::aidl::android::net::RouteInfoParcel& in_routeInfo) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherOffloadRuleAdd(const ::aidl::android::net::TetherOffloadRuleParcel& in_rule) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherOffloadRuleRemove(const ::aidl::android::net::TetherOffloadRuleParcel& in_rule) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherOffloadGetStats(std::vector<::aidl::android::net::TetherStatsParcel>* _aidl_return) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherOffloadSetInterfaceQuota(int32_t in_ifIndex, int64_t in_quotaBytes) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus tetherOffloadGetAndClearStats(int32_t in_ifIndex, ::aidl::android::net::TetherStatsParcel* _aidl_return) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkCreate(const ::aidl::android::net::NativeNetworkConfig& in_config) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkAddUidRangesParcel(const ::aidl::android::net::netd::aidl::NativeUidRangeConfig& in_uidRangesConfig) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkRemoveUidRangesParcel(const ::aidl::android::net::netd::aidl::NativeUidRangeConfig& in_uidRangesConfig) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus ipSecMigrate(const ::aidl::android::net::IpSecMigrateInfoParcel& in_migrateInfo) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setNetworkAllowlist(const std::vector<::aidl::android::net::netd::aidl::NativeUidRangeConfig>& in_allowedNetworks) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus networkAllowBypassVpnOnNetwork(bool in_allow, int32_t in_uid, int32_t in_netId) override { return ::ndk::ScopedAStatus::ok(); }
};

class SmtDnsResolver : public ::aidl::android::net::BnDnsResolver {
  public:
    ::ndk::ScopedAStatus isAlive(bool* _aidl_return) override { if (_aidl_return) *_aidl_return = true; return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus registerEventListener(const std::shared_ptr<::aidl::android::net::metrics::INetdEventListener>& in_listener) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setResolverConfiguration(const ::aidl::android::net::ResolverParamsParcel& in_resolverParams) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus getResolverInfo(int32_t in_netId, std::vector<std::string>* out_servers, std::vector<std::string>* out_domains, std::vector<std::string>* out_tlsServers, std::vector<int32_t>* out_params, std::vector<int32_t>* out_stats, std::vector<int32_t>* out_wait_for_pending_req_timeout_count) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus startPrefix64Discovery(int32_t in_netId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus stopPrefix64Discovery(int32_t in_netId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus getPrefix64(int32_t in_netId, std::string* _aidl_return) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus createNetworkCache(int32_t in_netId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus destroyNetworkCache(int32_t in_netId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setLogSeverity(int32_t in_logSeverity) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus flushNetworkCache(int32_t in_netId) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setPrefix64(int32_t in_netId, const std::string& in_prefix) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus registerUnsolicitedEventListener(const std::shared_ptr<::aidl::android::net::resolv::aidl::IDnsResolverUnsolicitedEventListener>& in_listener) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setResolverOptions(int32_t in_netId, const ::aidl::android::net::ResolverOptionsParcel& in_optionParams) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setAllowBypassPrivateDnsOnNetwork(int32_t in_netId, int32_t in_uid, bool in_allowed) override { return ::ndk::ScopedAStatus::ok(); }
    ::ndk::ScopedAStatus setDnsForwarding(int32_t in_downstreamIfIndex, const std::optional<::aidl::android::net::resolv::aidl::DnsForwardingParamsParcel>& in_upstreamParams) override { return ::ndk::ScopedAStatus::ok(); }
};

}  // namespace smt_hal
