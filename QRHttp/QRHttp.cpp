/*
 Server.cpp
 简单的 C++11 + Winsock HTTP 文件服务器（Windows）。
 在 VS2022 下编译：/std:c++11（在 Project Properties 中设置）。
*/
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <algorithm>
#include <iomanip>
#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Iphlpapi.lib")

#ifndef GAA_FLAG_SKIP_ANYCAST
#define GAA_FLAG_SKIP_ANYCAST        0x0002
#endif
#ifndef GAA_FLAG_SKIP_MULTICAST
#define GAA_FLAG_SKIP_MULTICAST      0x0004
#endif
#ifndef GAA_FLAG_SKIP_DNS_SERVER
#define GAA_FLAG_SKIP_DNS_SERVER     0x0008
#endif

static const int SERVER_PORT = 8080;
static const int BACKLOG = 10;
static const int RECV_BUF = 8192;

// 简单的 URL 编码/解码
std::string url_encode(const std::string& value) {
    std::ostringstream escaped;
    escaped.fill('0');
    escaped << std::hex;
    for (auto c : value) {
        if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
            escaped << c;
        }
        else if (c == ' ') {
            escaped << '+';
        }
        else {
            escaped << '%' << std::uppercase << std::setw(2) << int((unsigned char)c) << std::nouppercase;
        }
    }
    return escaped.str();
}

std::string url_decode(const std::string& src) {
    std::string ret;
    char ch;
    int i, ii;
    for (i = 0; i < (int)src.length(); ++i) {
        if (src[i] == '%') {
            sscanf_s(src.substr(i + 1, 2).c_str(), "%x", &ii);
            ch = static_cast<char>(ii);
            ret += ch;
            i = i + 2;
        }
        else if (src[i] == '+') {
            ret += ' ';
        }
        else {
            ret += src[i];
        }
    }
    return ret;
}

std::string get_local_ipv4() {
    // 优先通过 GetAdaptersAddresses 枚举物理网卡（以太网/Wi-Fi），忽略环回与隧道/虚拟接口
    ULONG family = AF_INET;
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG outBufLen = 0;
    DWORD rc = GetAdaptersAddresses(family, flags, NULL, NULL, &outBufLen);
    if (rc != ERROR_BUFFER_OVERFLOW && rc != ERROR_SUCCESS) {
        // 回退到旧方法
        char hostname[256] = { 0 };
        if (gethostname(hostname, sizeof(hostname)) != 0) return "127.0.0.1";
        addrinfo hints = { 0 }, * res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(hostname, NULL, &hints, &res) != 0) return "127.0.0.1";
        char ipstr[INET_ADDRSTRLEN] = "127.0.0.1";
        for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
            sockaddr_in* ipv4 = reinterpret_cast<sockaddr_in*>(p->ai_addr);
            inet_ntop(AF_INET, &(ipv4->sin_addr), ipstr, sizeof(ipstr));
            break;
        }
        freeaddrinfo(res);
        return std::string(ipstr);
    }

    std::vector<BYTE> buffer(outBufLen);
    PIP_ADAPTER_ADDRESSES adapters = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());
    rc = GetAdaptersAddresses(family, flags, NULL, adapters, &outBufLen);
    if (rc != NO_ERROR) {
        return "127.0.0.1";
    }

    for (PIP_ADAPTER_ADDRESSES aa = adapters; aa != nullptr; aa = aa->Next) {
        // 只挑选物理接口：以太网(6) 或 Wi-Fi(71)，并且接口必须处于运行状态
        if (aa->OperStatus != IfOperStatusUp) continue;
        if (aa->IfType != IF_TYPE_ETHERNET_CSMACD && aa->IfType != IF_TYPE_IEEE80211) continue;
        // 有时虚拟接口也可能报告为上面类型，尝试用物理地址长度进一步筛选（0 表示无物理地址）
        if (aa->PhysicalAddressLength == 0) continue;

        // 枚举该适配器的单播地址
        for (PIP_ADAPTER_UNICAST_ADDRESS_LH ua = aa->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
            SOCKADDR* sa = ua->Address.lpSockaddr;
            if (sa && sa->sa_family == AF_INET) {
                sockaddr_in* ipv4 = reinterpret_cast<sockaddr_in*>(sa);
                char ipstr[INET_ADDRSTRLEN] = { 0 };
                inet_ntop(AF_INET, &(ipv4->sin_addr), ipstr, sizeof(ipstr));
                std::string s(ipstr);
                // 跳过环回地址
                if (s.rfind("127.", 0) == 0) continue;
                return s;
            }
        }
    }

    // 未找到合适接口时回退到旧方法
    char hostname[256] = { 0 };
    if (gethostname(hostname, sizeof(hostname)) != 0) return "127.0.0.1";
    addrinfo hints = { 0 }, * res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(hostname, NULL, &hints, &res) != 0) return "127.0.0.1";
    char ipstr[INET_ADDRSTRLEN] = "127.0.0.1";
    for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
        sockaddr_in* ipv4 = reinterpret_cast<sockaddr_in*>(p->ai_addr);
        inet_ntop(AF_INET, &(ipv4->sin_addr), ipstr, sizeof(ipstr));
        break;
    }
    freeaddrinfo(res);
    return std::string(ipstr);
}

std::string content_type_from_extension(const std::string& name) {
    auto pos = name.find_last_of('.');
    if (pos == std::string::npos) return "application/octet-stream";
    std::string ext = name.substr(pos + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (ext == "html" || ext == "htm") return "text/html; charset=GBK2312";
    if (ext == "txt") return "text/plain; charset=GBK2312";
    if (ext == "css") return "text/css";
    if (ext == "js") return "application/javascript";
    if (ext == "json") return "application/json";
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "gif") return "image/gif";
    if (ext == "pdf") return "application/pdf";
    return "application/octet-stream";
}

std::string http_response_header(int code, const std::string& status, const std::string& contentType, size_t contentLength, const std::vector<std::pair<std::string, std::string>>& extraHeaders = {}) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << code << " " << status << "\r\n";
    oss << "Content-Type: " << contentType << "\r\n";
    oss << "Content-Length: " << contentLength << "\r\n";
    oss << "Connection: close\r\n";
    for (auto& h : extraHeaders) {
        oss << h.first << ": " << h.second << "\r\n";
    }
    oss << "\r\n";
    return oss.str();
}

// 列出当前目录下文件（不递归），返回 HTML 列表
std::string build_index_html(const std::string& serverAddr) {
    std::ostringstream html;
    html << "<!doctype html>\n<html><head><meta charset=\"GBK2312\"><title>文件服务器</title></head><body>\n";
    html << "<h2>文件服务器</h2>\n";
    // 二维码使用外部 API（无需服务器生成图片）
    std::string qrData = url_encode(serverAddr);

    std::string qrUrl = "https://api.qrserver.com/v1/create-qr-code/?size=300x300&data=" + qrData;
    //html <<"<p>服务器地址:<br>"<< qrData<< "< / p>\n";
    html << "<p>扫码访问：<br><img src=\"" << qrUrl << "\" alt=\"qr\"></p>\n";
    html << "<h3>文件列表</h3>\n<ul>\n";

    WIN32_FIND_DATAA findData;
    HANDLE hFind = FindFirstFileA("*", &findData);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (!(findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                std::string name = findData.cFileName;
                std::string encoded = url_encode(name);
                html << "<li>" << name << " &nbsp; [<a href=\"/files/" << encoded << "\">view</a>] [<a href=\"/download/" << encoded << "\">download</a>]</li>\n";
            }
        } while (FindNextFileA(hFind, &findData) != 0);
        FindClose(hFind);
    }
    else {
        html << "<li>(无法读取目录)</li>\n";
    }

    html << "</ul>\n</body></html>\n";
    return html.str();
}

// 读取整个文件到内存（二进制）
bool read_file_bytes(const std::string& path, std::vector<char>& out) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size)) { CloseHandle(h); return false; }
    out.resize((size_t)size.QuadPart);
    DWORD read = 0;
    BOOL ok = ReadFile(h, out.data(), (DWORD)out.size(), &read, NULL);
    CloseHandle(h);
    return ok && read == out.size();
}

// 简单路径清理，拒绝包含 ".."，并去掉前导 '/'
bool sanitize_path(const std::string& raw, std::string& out) {
    if (raw.find("..") != std::string::npos) return false;
    if (!raw.empty() && raw[0] == '/') out = raw.substr(1); else out = raw;
    // decode percent-encoding
    out = url_decode(out);
    return true;
}

void handle_client(SOCKET clientSock, const std::string& serverAddr) {
    std::vector<char> buf(RECV_BUF);
    std::string request;
    int received;
    // 读取请求头（简单实现）
    while ((received = recv(clientSock, buf.data(), (int)buf.size(), 0)) > 0) {
        request.append(buf.data(), buf.data() + received);
        if (request.find("\r\n\r\n") != std::string::npos) break;
    }
    if (received <= 0) { closesocket(clientSock); return; }

    // 解析请求行： METHOD PATH HTTP/1.1
    std::istringstream reqstream(request);
    std::string method, path, httpver;
    reqstream >> method >> path >> httpver;
    if (method != "GET") {
        std::string body = "Method Not Allowed";
        std::string hdr = http_response_header(405, "Method Not Allowed", "text/plain", body.size());
        send(clientSock, hdr.c_str(), (int)hdr.size(), 0);
        send(clientSock, body.c_str(), (int)body.size(), 0);
        closesocket(clientSock);
        return;
    }

    // 根：返回目录 + 二维码
    if (path == "/" || path == "") {
        std::string html = build_index_html(serverAddr);
        std::string hdr = http_response_header(200, "OK", "text/html; charset=GBK2312", html.size());
        send(clientSock, hdr.c_str(), (int)hdr.size(), 0);
        send(clientSock, html.c_str(), (int)html.size(), 0);
        closesocket(clientSock);
        return;
    }

    // /files/<name> 直接返回文件
    if (path.rfind("/files/", 0) == 0 || path.rfind("/download/", 0) == 0) {
        bool isDownload = (path.rfind("/download/", 0) == 0);
        std::string raw = path.substr(isDownload ? 10 : 7); // remove prefix
        std::string filePath;
        if (!sanitize_path(raw, filePath)) {
            std::string body = "Invalid path";
            std::string hdr = http_response_header(400, "Bad Request", "text/plain", body.size());
            send(clientSock, hdr.c_str(), (int)hdr.size(), 0);
            send(clientSock, body.c_str(), (int)body.size(), 0);
            closesocket(clientSock);
            return;
        }
        // open file
        std::vector<char> fileBytes;
        if (!read_file_bytes(filePath, fileBytes)) {
            std::string body = "Not Found";
            std::string hdr = http_response_header(404, "Not Found", "text/plain", body.size());
            send(clientSock, hdr.c_str(), (int)hdr.size(), 0);
            send(clientSock, body.c_str(), (int)body.size(), 0);
            closesocket(clientSock);
            return;
        }
        std::string ctype = content_type_from_extension(filePath);
        std::vector<std::pair<std::string, std::string>> extra;
        if (isDownload) {
            // 强制下载
            std::string filenameOnly = filePath;
            auto p = filenameOnly.find_last_of("\\/");
            if (p != std::string::npos) filenameOnly = filenameOnly.substr(p + 1);
            extra.push_back({ "Content-Disposition", std::string("attachment; filename=\"") + filenameOnly + "\"" });
        }
        std::string hdr = http_response_header(200, "OK", ctype, fileBytes.size(), extra);
        send(clientSock, hdr.c_str(), (int)hdr.size(), 0);
        // 发送二进制内容
        size_t sentTotal = 0;
        while (sentTotal < fileBytes.size()) {
            int toSend = (int)std::min<size_t>(fileBytes.size() - sentTotal, 8192);
            int s = send(clientSock, fileBytes.data() + sentTotal, toSend, 0);
            if (s <= 0) break;
            sentTotal += s;
        }
        closesocket(clientSock);
        return;
    }

    // 其他 - 404
    {
        std::string body = "Not Found";
        std::string hdr = http_response_header(404, "Not Found", "text/plain", body.size());
        send(clientSock, hdr.c_str(), (int)hdr.size(), 0);
        send(clientSock, body.c_str(), (int)body.size(), 0);
        closesocket(clientSock);
        return;
    }
}

int main(int argc, char* argv[]) {
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }

    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == INVALID_SOCKET) {
        std::cerr << "socket() failed\n";
        WSACleanup();
        return 1;
    }

    // 读取命令行参数：如果提供第一个参数则作为绑定与显示的 IP（例如：程序.exe 192.168.1.10）
 // 如果不提供，则枚举物理网卡并取第一个 IPv4，否则回退到 127.0.0.1
    std::string ipArg;
    if (argc >= 2) ipArg = argv[1];

    std::string displayIp;
    sockaddr_in srv;
    srv.sin_family = AF_INET;
    srv.sin_addr.s_addr = INADDR_ANY;
    srv.sin_port = htons(SERVER_PORT);

    // allow reuse
    char opt = 1;
    setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    if (bind(listenSock, (sockaddr*)&srv, sizeof(srv)) == SOCKET_ERROR) {
        std::cerr << "bind() failed\n";
        closesocket(listenSock);
        WSACleanup();
        return 1;
    }

    if (listen(listenSock, BACKLOG) == SOCKET_ERROR) {
        std::cerr << "listen() failed\n";
        closesocket(listenSock);
        WSACleanup();
        return 1;
    }

    // 尝试将参数解析为 IPv4 地址并绑定
    IN_ADDR inaddr;
    if (InetPtonA(AF_INET, ipArg.c_str(), &inaddr) == 1) {
        srv.sin_addr = inaddr;
        displayIp = ipArg;
    }

    std::string ip = displayIp;
    std::ostringstream addross;
    addross << "http://" << ip << ":" << SERVER_PORT;
    std::string serverAddr = addross.str();

    std::cout << "Server running at " << serverAddr << "\n";
    std::cout << "Place files to share into the server's working directory and open " << serverAddr << " in a browser or scan the QR code.\n";

    while (true) {
        sockaddr_in clientAddr;
        int addrlen = sizeof(clientAddr);
        SOCKET clientSock = accept(listenSock, (sockaddr*)&clientAddr, &addrlen);
        if (clientSock == INVALID_SOCKET) {
            std::cerr << "accept() failed\n";
            break;
        }
        // 每个连接交给一个线程处理（简单示例）
        std::thread t(handle_client, clientSock, serverAddr);
        t.detach();
    }

    closesocket(listenSock);
    WSACleanup();
    return 0;
}