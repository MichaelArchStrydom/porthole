// Announces a pretend Porthole host on the local network for a few seconds, the way the Mac app does.   advertise
// <name> <port> <seconds>
#include <winsock2.h>
#include <windows.h>
#include <windns.h>
#include <cstdio>
#include <string>
static HANDLE done;
static DWORD result;

static VOID WINAPI cb(DWORD st, PVOID, PDNS_SERVICE_INSTANCE i) {
    result = st;
    if (i) DnsServiceFreeInstance(i);
    SetEvent(done);
}

int main(int, char** v) {
    std::string n = v[1];
    std::wstring inst(n.begin(), n.end());
    inst += L"._porthole._tcp.local";
    wchar_t host[256];
    DWORD c = 256;
    GetComputerNameExW(ComputerNameDnsHostname, host, &c);
    std::wstring h = std::wstring(host) + L".local";
    done = CreateEventW(0, 0, 0, 0);
    DNS_SERVICE_REGISTER_REQUEST q{};
    q.Version = DNS_QUERY_REQUEST_VERSION1;
    q.pServiceInstance = DnsServiceConstructInstance(inst.c_str(), h.c_str(), nullptr, nullptr, (WORD)atoi(v[2]), 0, 0,
                                                     0, nullptr, nullptr);
    q.pRegisterCompletionCallback = cb;
    DWORD s = DnsServiceRegister(&q, nullptr);
    if (s != DNS_REQUEST_PENDING) {
        printf("failed %lu\n", s);
        return 1;
    }
    WaitForSingleObject(done, 5000);
    printf(result ? "failed %lu\n" : "registered\n", result);
    fflush(stdout);
    Sleep(atoi(v[3]) * 1000);
    DnsServiceDeRegister(&q, nullptr);
    WaitForSingleObject(done, 2000);
    return 0;
}
