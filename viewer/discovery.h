// Finds computers running Porthole on the local network, using Windows' own Bonjour support.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

struct FoundHost {
    std::string name, addr;
    uint16_t port = 0;
};

void startDiscovery(std::function<void(FoundHost)> found);  // the callback runs on another thread
void stopDiscovery();
