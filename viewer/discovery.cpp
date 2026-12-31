#include <winsock2.h>
#include "discovery.h"
#include "util.h"
#include "../core/bytes.h"
#include <windns.h>
#include <ws2tcpip.h>

static std::function<void(FoundHost)> g_found;
static DNS_SERVICE_CANCEL g_cancel;
static bool g_on = false;

static VOID WINAPI onResolve(DWORD st, PVOID, PDNS_SERVICE_INSTANCE in) {
    if (st == ERROR_SUCCESS && in) {
        FoundHost f;
        std::wstring n = in->pszInstanceName ? in->pszInstanceName : L"";
        if (auto p = n.find(L"._porthole"); p != n.npos) n.resize(p);
        f.name = label(narrow(n));
        f.port = in->wPort;
        if (in->ip4Address) {
            char b[32];
            in_addr a;
            a.s_addr = *in->ip4Address;
            inet_ntop(AF_INET, &a, b, sizeof b);
            f.addr = b;
        } else if (in->pszHostName)
            f.addr = narrow(in->pszHostName);
        if (!f.name.empty() && !f.addr.empty() && f.addr.size() < 256 && f.port && g_found) g_found(f);
    }
    if (in) DnsServiceFreeInstance(in);
}

static VOID WINAPI onBrowse(DWORD st, PVOID, PDNS_RECORD rec) {
    if (st != ERROR_SUCCESS) return;
    for (auto r = rec; r; r = r->pNext)
        if (r->wType == DNS_TYPE_PTR && r->Data.PTR.pNameHost) {
            DNS_SERVICE_RESOLVE_REQUEST q{};
            q.Version = DNS_QUERY_REQUEST_VERSION1;
            q.QueryName = (PWSTR)r->Data.PTR.pNameHost;
            q.pResolveCompletionCallback = onResolve;
            static thread_local DNS_SERVICE_CANCEL c;
            DnsServiceResolve(&q, &c);
        }
    DnsRecordListFree(rec, DnsFreeRecordList);
}

void startDiscovery(std::function<void(FoundHost)> f) {
    if (g_on) return;
    g_found = std::move(f);
    static wchar_t name[] = L"_porthole._tcp.local";
    DNS_SERVICE_BROWSE_REQUEST q{};
    q.Version = DNS_QUERY_REQUEST_VERSION1;
    q.QueryName = name;
    q.pBrowseCallback = onBrowse;
    g_on = DnsServiceBrowse(&q, &g_cancel) == DNS_REQUEST_PENDING;
}

void stopDiscovery() {
    if (g_on) {
        DnsServiceBrowseCancel(&g_cancel);
        g_on = false;
    }
}
