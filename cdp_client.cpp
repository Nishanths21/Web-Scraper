#include "cdp_client.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <string>
#include <vector>
#include <iostream>
#include <sstream>
#include <algorithm>
#include <random>

// Forward declare httpRequest
static bool httpRequest(const std::string& host, int port, const std::string& path, const std::string& method, std::string& outBody);

static std::string base64_encode(const std::string &in) {
    static const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val=0, valb=-6;
    for (unsigned char c : in) {
        val = (val<<8) + c;
        valb += 8;
        while (valb>=0) {
            out.push_back(tbl[(val>>valb)&0x3F]);
            valb-=6;
        }
    }
    if (valb>-6) out.push_back(tbl[((val<<8)>>(valb+8))&0x3F]);
    while (out.size()%4) out.push_back('=');
    return out;
}

static bool httpGet(const std::string& host, int port, const std::string& path, std::string& outBody) {
    return httpRequest(host, port, path, "GET", outBody);
}

static bool httpPut(const std::string& host, int port, const std::string& path, std::string& outBody) {
    return httpRequest(host, port, path, "PUT", outBody);
}

static bool httpRequest(const std::string& host, int port, const std::string& path, const std::string& method, std::string& outBody) {
    std::wstring wHost(host.begin(), host.end());
    std::wstring wPath(path.begin(), path.end());
    std::wstring wMethod(method.begin(), method.end());

    HINTERNET hSession = WinHttpOpen(L"CDPClient/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;

    HINTERNET hConnect = WinHttpConnect(hSession, wHost.c_str(), port, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return false; }

    HINTERNET hRequest = WinHttpOpenRequest(hConnect, wMethod.c_str(), wPath.c_str(), NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!hRequest) { WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false; }

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false;
    }
    if (!WinHttpReceiveResponse(hRequest, NULL)) { WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false; }

    DWORD dwRead = 0;
    const DWORD BUF = 8192;
    std::vector<char> buf(BUF);
    outBody.clear();
    while (WinHttpReadData(hRequest, buf.data(), BUF, &dwRead) && dwRead > 0) {
        outBody.append(buf.data(), buf.data()+dwRead);
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return true;
}

static bool extractJsonString(const std::string& src, const std::string& key, std::string& value) {
    std::string needle = '"' + key + '"';
    size_t pos = src.find(needle);
    if (pos == std::string::npos) return false;
    size_t colon = src.find(':', pos + needle.size());
    if (colon == std::string::npos) return false;
    size_t firstQuote = src.find('"', colon+1);
    if (firstQuote == std::string::npos) return false;
    size_t secondQuote = src.find('"', firstQuote+1);
    if (secondQuote == std::string::npos) return false;
    value = src.substr(firstQuote+1, secondQuote-firstQuote-1);
    return true;
}

static std::string make_ws_key() {
    std::string randBytes(16, '\0');
    std::random_device rd;
    for (int i = 0; i < 16; ++i) randBytes[i] = static_cast<char>(rd() & 0xFF);
    return base64_encode(randBytes);
}

static bool ws_send_text(SOCKET s, const std::string& msg) {
    std::vector<unsigned char> frame;
    unsigned char first = 0x81;
    frame.push_back(first);

    size_t len = msg.size();
    if (len <= 125) {
        frame.push_back(0x80 | static_cast<unsigned char>(len));
    } else if (len <= 65535) {
        frame.push_back(0x80 | 126);
        frame.push_back((len >> 8) & 0xFF);
        frame.push_back(len & 0xFF);
    } else {
        frame.push_back(0x80 | 127);
        for (int i = 7; i >= 0; --i) frame.push_back((len >> (8*i)) & 0xFF);
    }

    unsigned char mask[4];
    std::random_device rd;
    for (int i = 0; i < 4; ++i) mask[i] = static_cast<unsigned char>(rd());
    frame.insert(frame.end(), mask, mask+4);

    for (size_t i = 0; i < len; ++i) {
        frame.push_back(static_cast<unsigned char>(msg[i]) ^ mask[i % 4]);
    }

    int sent = 0;
    int total = (int)frame.size();
    const char* data = reinterpret_cast<const char*>(frame.data());
    while (sent < total) {
        int n = send(s, data + sent, total - sent, 0);
        if (n == SOCKET_ERROR) return false;
        sent += n;
    }
    return true;
}

static bool ws_recv_text(SOCKET s, std::string& out, int timeoutSeconds) {
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(s, &readfds);
    timeval tv;
    tv.tv_sec = timeoutSeconds;
    tv.tv_usec = 0;
    int rv = select(0, &readfds, NULL, NULL, &tv);
    if (rv <= 0) return false;

    unsigned char hdr[2];
    int r = recv(s, reinterpret_cast<char*>(hdr), 2, 0);
    if (r != 2) return false;
    
    uint64_t payloadLen = hdr[1] & 0x7F;
    if (payloadLen == 126) {
        unsigned char ext[2]; 
        if (recv(s, reinterpret_cast<char*>(ext), 2, 0) != 2) return false;
        payloadLen = (ext[0]<<8) | ext[1];
    } else if (payloadLen == 127) {
        unsigned char ext[8]; 
        if (recv(s, reinterpret_cast<char*>(ext), 8, 0) != 8) return false;
        payloadLen = 0;
        for (int i=0;i<8;i++) payloadLen = (payloadLen<<8) | ext[i];
    }
    
    bool masked = (hdr[1] & 0x80) != 0;
    unsigned char mask[4];
    if (masked) {
        if (recv(s, reinterpret_cast<char*>(mask), 4, 0) != 4) return false;
    }
    
    std::string payload;
    payload.resize(payloadLen);
    size_t recvd = 0;
    while (recvd < payloadLen) {
        int n = recv(s, &payload[recvd], (int)(payloadLen - recvd), 0);
        if (n <= 0) return false;
        recvd += n;
    }
    
    if (masked) {
        for (size_t i=0;i<payloadLen;i++) payload[i] ^= mask[i%4];
    }
    out = payload;
    return true;
}

static bool find_chrome_path(std::string& outPath) {
    char buf[MAX_PATH];
    DWORD len = GetEnvironmentVariableA("CHROME_PATH", buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) { outPath = std::string(buf); return true; }

    const char* candidates[] = {
        "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
        "C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe",
        "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
        "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe"
    };
    for (auto p : candidates) {
        if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { outPath = p; return true; }
    }
    return false;
}

std::vector<std::string> captureNetworkPDFs(const std::string& url, int remote_debug_port, int timeoutSeconds) {
    std::vector<std::string> results;

    std::string chromePath;
    if (!find_chrome_path(chromePath)) {
        std::cerr << "CDP: Chrome not found" << std::endl;
        return results;
    }

    char tmpPath[MAX_PATH];
    GetTempPathA(MAX_PATH, tmpPath);
    std::string userData = std::string(tmpPath) + "cdp_scraper_profile";
    CreateDirectoryA(userData.c_str(), NULL);

    std::ostringstream cmd;
    cmd << '"' << chromePath << '"'
        << " --remote-debugging-port=" << remote_debug_port
        << " --user-data-dir=" << '"' << userData << '"'
        << " --no-first-run --no-default-browser-check --disable-gpu --disable-extensions"
        << " --headless --hide-scrollbars"
        << ' ' << '"' << url << '"';

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    std::string cmdStr = cmd.str();
    if (!CreateProcessA(NULL, (LPSTR)cmdStr.c_str(), NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        std::cerr << "CDP: Failed to start Chrome" << std::endl;
        return results;
    }

    std::string json;
    std::string host = "127.0.0.1";
    bool ok = false;
    for (int i=0;i<40;i++) {
        Sleep(250);
        if (httpGet(host, remote_debug_port, "/json/version", json)) { ok=true; break; }
    }
    if (!ok) {
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        return results;
    }

    std::string wsUrl;
    if (!extractJsonString(json, "webSocketDebuggerUrl", wsUrl)) {
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        return results;
    }

    std::string urlcopy = wsUrl;
    if (urlcopy.rfind("ws://",0)==0) urlcopy = urlcopy.substr(5);
    else if (urlcopy.rfind("wss://",0)==0) urlcopy = urlcopy.substr(6);

    size_t slash = urlcopy.find('/');
    std::string hostport = (slash==std::string::npos) ? urlcopy : urlcopy.substr(0, slash);
    std::string wsPath = (slash==std::string::npos) ? "/" : urlcopy.substr(slash);

    std::string hostname = hostport;
    int port = remote_debug_port;
    size_t colon = hostport.find(':');
    if (colon != std::string::npos) {
        hostname = hostport.substr(0, colon);
        port = atoi(hostport.substr(colon+1).c_str());
    }

    WSADATA wsa;
    WSAStartup(MAKEWORD(2,2), &wsa);

    addrinfo hints, *res = NULL;
    ZeroMemory(&hints, sizeof(hints)); hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    char sport[16]; sprintf_s(sport, "%d", port);
    if (getaddrinfo(hostname.c_str(), sport, &hints, &res) != 0) { 
        WSACleanup(); TerminateProcess(pi.hProcess, 0); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); 
        return results; 
    }

    SOCKET s = INVALID_SOCKET;
    for (addrinfo* p=res;p;p=p->ai_next) {
        s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        if (connect(s, p->ai_addr, (int)p->ai_addrlen) == 0) break;
        closesocket(s); s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) { WSACleanup(); TerminateProcess(pi.hProcess, 0); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return results; }

    std::string secKey = make_ws_key();
    std::ostringstream req;
    req << "GET " << wsPath << " HTTP/1.1\r\nHost: " << hostname << ":" << port << "\r\n";
    req << "Upgrade: websocket\r\nConnection: Upgrade\r\n";
    req << "Sec-WebSocket-Key: " << secKey << "\r\nSec-WebSocket-Version: 13\r\n\r\n";

    std::string reqStr = req.str();
    send(s, reqStr.c_str(), (int)reqStr.size(), 0);

    char buf[2048];
    int n = recv(s, buf, 2047, 0);
    if (n <= 0 || std::string(buf).find(" 101 ") == std::string::npos) {
        closesocket(s); WSACleanup(); TerminateProcess(pi.hProcess, 0); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); 
        return results;
    }

    ws_send_text(s, "{\"id\":1,\"method\":\"Network.enable\"}");
    ws_send_text(s, "{\"id\":2,\"method\":\"Page.enable\"}");
    
    std::ostringstream nav;
    nav << "{\"id\":5,\"method\":\"Page.navigate\",\"params\":{\"url\":\"";
    for (char c : url) {
        if (c == '"' || c == '\\') nav << '\\' << c; else nav << c;
    }
    nav << "\"}}";
    ws_send_text(s, nav.str());

    Sleep(500);

    DWORD start = GetTickCount();
    while ((GetTickCount() - start) / 1000 < (DWORD)timeoutSeconds) {
        std::string msg;
        if (!ws_recv_text(s, msg, 1)) continue;
        
        if (msg.find("Network.responseReceived") != std::string::npos || msg.find("Network.requestWillBeSent") != std::string::npos) {
            std::string u;
            extractJsonString(msg, "url", u);
            if (!u.empty()) {
                std::string lower = u;
                std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
                if (lower.find(".pdf") != std::string::npos) {
                    results.push_back(u);
                }
            }
        }
    }

    closesocket(s);
    WSACleanup();
    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);

    std::sort(results.begin(), results.end());
    results.erase(std::unique(results.begin(), results.end()), results.end());

    return results;
}
