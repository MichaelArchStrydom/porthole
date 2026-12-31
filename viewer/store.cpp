#include "store.h"
#include "util.h"
#include <shlobj.h>
#include <wincrypt.h>
#include <sstream>

std::wstring dataDir() {
    static std::wstring dir = [] {
        wchar_t env[MAX_PATH];
        std::wstring d;
        if (DWORD n = GetEnvironmentVariableW(L"PORTHOLE_HOME", env, MAX_PATH); n && n < MAX_PATH)
            d = env;
        else {
            PWSTR p = nullptr;
            SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p);
            d = std::wstring(p) + L"\\Porthole";
            CoTaskMemFree(p);
        }
        SHCreateDirectoryExW(nullptr, d.c_str(), nullptr);
        return d;
    }();
    return dir;
}

static bool readFile(const std::wstring& p, Bytes& out) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    if (sz.QuadPart > (16 << 20)) {
        CloseHandle(h);
        return false;
    }
    out.resize((size_t)sz.QuadPart);
    DWORD got = 0;
    BOOL r = out.empty() || ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr);
    CloseHandle(h);
    return r && got == out.size();
}

void writeFileAtomic(const std::wstring& p, const Bytes& d) {
    std::wstring t = p + L".tmp";
    HANDLE h = CreateFileW(t.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot write settings");
    DWORD n = 0;
    BOOL ok = WriteFile(h, d.data(), (DWORD)d.size(), &n, nullptr) && FlushFileBuffers(h);
    CloseHandle(h);
    // Another program, such as an antivirus or a backup, may have the old file open for a moment.
    for (int i = 0; ok && !MoveFileExW(t.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING); i++) {
        ok = i < 25;
        Sleep(10);
    }
    if (!ok) throw std::runtime_error("cannot write settings");
}

KeyPair loadIdentity() {
    std::wstring path = dataDir() + L"\\identity.bin";
    Bytes f;
    if (readFile(path, f)) {
        DATA_BLOB in{(DWORD)f.size(), f.data()}, out{};
        if (CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
            KeyPair k;
            bool good = out.cbData == 64;
            if (good) {
                memcpy(k.priv.data(), out.pbData, 32);
                memcpy(k.pub.data(), out.pbData + 32, 32);
            }
            SecureZeroMemory(out.pbData, out.cbData);
            LocalFree(out.pbData);
            if (good) return k;
        }
    }
    KeyPair k = x25519Generate();
    uint8_t raw[64];
    memcpy(raw, k.priv.data(), 32);
    memcpy(raw + 32, k.pub.data(), 32);
    DATA_BLOB in{64, raw}, out{};
    if (!CryptProtectData(&in, L"Porthole identity", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        throw std::runtime_error("cannot protect the identity key");
    SecureZeroMemory(raw, 64);
    writeFileAtomic(path, Bytes(out.pbData, out.pbData + out.cbData));
    LocalFree(out.pbData);
    return k;
}

// hosts.txt: public key <tab> address <tab> port <tab> name
std::vector<HostRec> loadHosts() {
    std::vector<HostRec> v;
    Bytes f;
    if (!readFile(dataDir() + L"\\hosts.txt", f)) return v;
    std::istringstream in(std::string(f.begin(), f.end()));
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream l(line);
        std::string k, a, p, n;
        std::getline(l, k, '\t');
        std::getline(l, a, '\t');
        std::getline(l, p, '\t');
        std::getline(l, n, '\t');
        if (k.size() != 64 || k.find_first_not_of("0123456789abcdef") != std::string::npos) continue;
        HostRec r;
        for (int i = 0; i < 32; i++) r.pub[i] = (uint8_t)std::stoi(k.substr(i * 2, 2), nullptr, 16);
        r.addr = a;
        r.port = (uint16_t)atoi(p.c_str());
        r.name = n;
        if (r.port) v.push_back(r);
    }
    return v;
}

static std::string clean(std::string s) {
    for (char& c : s)
        if ((unsigned char)c < 32) c = ' ';
    return s;
}

void saveHosts(const std::vector<HostRec>& v) {
    std::string s;
    for (auto& r : v)
        s += hex(r.pub.data(), 32) + "\t" + clean(r.addr) + "\t" + std::to_string(r.port) + "\t" + clean(r.name) + "\n";
    writeFileAtomic(dataDir() + L"\\hosts.txt", Bytes(s.begin(), s.end()));
}

static std::map<std::string, std::string>& settings() {
    static std::map<std::string, std::string> m = [] {
        std::map<std::string, std::string> r;
        Bytes f;
        if (readFile(dataDir() + L"\\settings.txt", f)) {
            std::istringstream in(std::string(f.begin(), f.end()));
            std::string l;
            if (l.empty() && f.size() > 2 && f[0] == 0xEF && f[1] == 0xBB) in.ignore(3);
            while (std::getline(in, l)) {
                while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
                if (auto e = l.find('='); e != std::string::npos) r[l.substr(0, e)] = l.substr(e + 1);
            }
        }
        return r;
    }();
    return m;
}

std::string getSetting(const std::string& k, const std::string& d) {
    auto i = settings().find(k);
    return i == settings().end() ? d : i->second;
}

void setSetting(const std::string& k, const std::string& v) {
    settings()[k] = clean(v);
    std::string s;
    for (auto& [a, b] : settings()) s += a + "=" + b + "\n";
    writeFileAtomic(dataDir() + L"\\settings.txt", Bytes(s.begin(), s.end()));
}
