#pragma once

#include <stdint.h>
#include <string>

bool wifiLeanStartSta(const char *ssid, const char *pass, const char *hostname,
                      uint32_t timeoutMs = 15000);
bool wifiLeanStartAp(const char *ssid, const char *pass);

bool wifiLeanIsConnected();
bool wifiLeanIsApMode();
std::string wifiLeanGetIp();
std::string wifiLeanGetSsid();
int wifiLeanGetRssi();
bool wifiLeanResolveHost(const char *host, uint32_t *outIpv4NetOrder);
