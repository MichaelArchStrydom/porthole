// What Porthole remembers, all under %APPDATA%\Porthole.
#pragma once
#include "../core/crypto.h"
#include "../core/proto.h"
#include <map>
#include <string>
#include <vector>

struct HostRec {
    Key32 pub{};
    std::string name, addr;
    uint16_t port = kPort;
};

std::wstring dataDir();  // created if missing; PORTHOLE_HOME overrides it for tests
KeyPair loadIdentity();  // encrypted with the Windows account (DPAPI)
std::vector<HostRec> loadHosts();
void saveHosts(const std::vector<HostRec>&);
std::string getSetting(const std::string& key, const std::string& def = "");
void setSetting(const std::string& key, const std::string& value);
void writeFileAtomic(const std::wstring& path, const Bytes& data);
