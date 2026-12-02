#include <drogon/drogon_test.h>

#include "bootstrap/WebhookTransport.h"

#include <string>
#include <vector>

using bootstrap::webhook::Target;

DROGON_TEST(Unit_P2_Webhook_TransportUrl_ParsesHostnameAndEffectivePort)
{
    Target target;
    CHECK(bootstrap::webhook::parseTargetUrl("https://hooks.example.com/events", target));
    CHECK(target.host == "hooks.example.com");
    CHECK(target.port == "443");
    CHECK(bootstrap::webhook::parseTargetUrl("https://hooks.example.com:8443/events", target));
    CHECK(target.host == "hooks.example.com");
    CHECK(target.port == "8443");
    CHECK(bootstrap::webhook::parseTargetUrl("https://hooks.example.com:0443/events", target));
    CHECK(target.port == "443");
    CHECK(bootstrap::webhook::parseTargetUrl("https://[2001:4860:4860::8888]/events", target));
    CHECK(target.host == "2001:4860:4860::8888");
    CHECK(target.port == "443");
    CHECK(!bootstrap::webhook::parseTargetUrl("http://hooks.example.com/events", target));
    CHECK(!bootstrap::webhook::parseTargetUrl("https://user:pass@hooks.example.com/events", target));
    CHECK(!bootstrap::webhook::parseTargetUrl("https://hooks.example.com:0/events", target));
}

DROGON_TEST(Unit_P2_Webhook_DnsPinning_BuildsPinnedEntriesWithBracketedIpv6)
{
    std::string entries;
    CHECK(bootstrap::webhook::buildResolveEntries(
      {"hooks.example.com", "8443"}, {"93.184.216.34", "2001:4860:4860::8888"}, entries));
    CHECK(entries == "hooks.example.com:8443:93.184.216.34,[2001:4860:4860::8888]");
    CHECK(!bootstrap::webhook::buildResolveEntries(
      {"hooks.example.com", "8443"}, {}, entries));
    CHECK(!bootstrap::webhook::buildResolveEntries(
      {"hooks.example.com", "8443"}, {"93.184.216.34", "127.0.0.1"}, entries));
    CHECK(!bootstrap::webhook::buildResolveEntries(
      {"hooks.example.com", "0"}, {"93.184.216.34"}, entries));
}

DROGON_TEST(Unit_P2_Webhook_AddressValidation_RejectsPrivateReservedAndMalformedAddresses)
{
    CHECK(bootstrap::webhook::isPublicAddress("93.184.216.34"));
    CHECK(bootstrap::webhook::isPublicAddress("2001:4860:4860::8888"));
    CHECK(!bootstrap::webhook::isPublicAddress("127.0.0.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("10.0.0.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("169.254.169.254"));
    CHECK(!bootstrap::webhook::isPublicAddress("100.64.0.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("192.0.2.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("198.51.100.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("203.0.113.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("224.0.0.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("240.0.0.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("::1"));
    CHECK(!bootstrap::webhook::isPublicAddress("::ffff:127.0.0.1"));
    CHECK(!bootstrap::webhook::isPublicAddress("fe80::1"));
    CHECK(!bootstrap::webhook::isPublicAddress("fc00::1"));
    CHECK(!bootstrap::webhook::isPublicAddress("ff02::1"));
    CHECK(!bootstrap::webhook::isPublicAddress("2001:db8::1"));
    CHECK(!bootstrap::webhook::isPublicAddress("100::1"));
    CHECK(!bootstrap::webhook::isPublicAddress("fec0::1"));
    CHECK(!bootstrap::webhook::isPublicAddress("64:ff9b:1::7f00:1"));
    CHECK(!bootstrap::webhook::isPublicAddress("64:ff9b::7f00:1"));
    CHECK(!bootstrap::webhook::isPublicAddress("not-an-ip"));
    CHECK(!bootstrap::webhook::isPublicAddress(std::string_view("8.8.8.8\0evil", 12)));
    CHECK(!bootstrap::webhook::isPublicAddress(""));
}
