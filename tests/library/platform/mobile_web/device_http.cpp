// LBSHIP-05 test transport. No installed game, files, shell commands or ADB reverse.
// stdin: NOVAHTTP1 count\n then count instances of "path size\n" + raw bytes.
// NOVAHTTP2 uses the same raw sizes but carries each file as lines of lowercase
// hex, 192 decoded bytes per line except the last. A zero-length item has no lines.
// stdout: ECHO total\n + bodies in the negotiated encoding, READY port\n, SENT index\n...
// STOP\n or EOF on the original pipe terminates the listener and emits DONE count\n.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif

namespace {

constexpr unsigned kMaxItems = 1024;
constexpr unsigned kMaxPath = 480;
constexpr unsigned kMaxBytes = 256u * 1024u * 1024u;
constexpr unsigned kMaxClients = 24;
constexpr unsigned kMaxSent = 16384;
constexpr int kMaxHeader = 16384;
constexpr int kChunk = 65536;
constexpr unsigned kBytesPerLine = 192;
constexpr uint64_t kIdleMs = 15000;
constexpr uint64_t kLifetimeMs = 30 * 60 * 1000;

#ifdef _WIN32
// Shared host test build. Pipe input must preserve all binary bytes, including 0x1a.
using Socket = SOCKET;
using AddressSize = int;
using PollFd = WSAPOLLFD;
constexpr Socket kInvalid = INVALID_SOCKET;

uint64_t NowMs() {
    return GetTickCount64();
}

bool NonBlocking(Socket fd) {
    u_long one = 1;
    return ioctlsocket(fd, FIONBIO, &one) == 0;
}

void Close(Socket fd) {
    closesocket(fd);
}

bool Again() {
    return WSAGetLastError() == WSAEWOULDBLOCK;
}

int Poll(PollFd* fds, unsigned count) {
    return WSAPoll(fds, count, 50);
}

int Input(char* data, int length, bool wait) {
    for (;;) {
        DWORD ready = 0;
        if (!PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE), nullptr, 0, nullptr, &ready, nullptr)) {
            return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
        }
        if (ready) {
            return _read(0, data, static_cast<unsigned>(length));
        }
        if (!wait) {
            return -2;
        }
        Sleep(1);
    }
}
#else
using Socket = int;
using AddressSize = socklen_t;
using PollFd = pollfd;
constexpr Socket kInvalid = -1;

uint64_t NowMs() {
    timespec value{};
    clock_gettime(CLOCK_MONOTONIC, &value);
    return static_cast<uint64_t>(value.tv_sec) * 1000 + static_cast<uint64_t>(value.tv_nsec) / 1000000;
}

bool NonBlocking(Socket fd) {
    const int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

void Close(Socket fd) {
    close(fd);
}

bool Again() {
    return errno == EWOULDBLOCK || errno == EINTR;
}

int Poll(PollFd* fds, unsigned count) {
    const int ready = poll(fds, count, 50);
    return ready < 0 && errno == EINTR ? 0 : ready;
}

int Input(char* data, int length, bool wait) {
    PollFd pipe{STDIN_FILENO, POLLIN, 0};
    for (;;) {
        const int ready = poll(&pipe, 1, wait ? 30000 : 0);
        if (ready == 0) {
            return wait ? -1 : -2;
        }
        const int n = ready < 0 ? -1 : static_cast<int>(read(STDIN_FILENO, data, static_cast<size_t>(length)));
        if (n >= 0 || errno != EINTR) {
            return n;
        }
    }
}
#endif

// ADB shell may translate line endings or treat control characters as EOF.
// Buffer the stream across item and STOP boundaries, including a STOP that
// arrived together with the last body. No read per character on the pipe.
class Reader {
public:
    int Read(char* dest, int limit, bool wait) {
        if (m_offset == m_size) {
            const int n = Input(m_buffer, kChunk, wait);
            if (n <= 0) {
                return n;
            }
            m_size = n;
            m_offset = 0;
        }
        const int available = m_size - m_offset;
        const int n = available < limit ? available : limit;
        memcpy(dest, m_buffer + m_offset, static_cast<size_t>(n));
        m_offset += n;
        return n;
    }

    bool Line(char (&line)[512]) {
        for (unsigned i = 0; i < sizeof(line); ++i) {
            if (Read(line + i, 1, true) != 1) {
                return false;
            }
            if (line[i] == '\r' && (Read(line + i, 1, true) != 1 || line[i] != '\n')) {
                return false;
            }
            if (line[i] == '\n') {
                line[i] = 0;
                return true;
            }
            if (line[i] < ' ' || line[i] > '~') {
                return false;
            }
        }
        return false;
    }

private:
    char m_buffer[kChunk]{};
    int m_offset = 0;
    int m_size = 0;
};

int Digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool ReadHex(Reader& reader, char* dest, unsigned size) {
    char line[512]{};
    while (size) {
        const unsigned n = size > kBytesPerLine ? kBytesPerLine : size;
        if (!reader.Line(line) || strlen(line) != 2 * n) {
            return false;
        }
        for (unsigned i = 0; i < n; ++i) {
            const int high = Digit(line[2 * i]);
            const int low = Digit(line[2 * i + 1]);
            if (high < 0 || low < 0) {
                return false;
            }
            dest[i] = static_cast<char>(high * 16 + low);
        }
        dest += n;
        size -= n;
    }
    return true;
}

bool WriteHex(const char* src, unsigned size) {
    constexpr char kDigits[] = "0123456789abcdef";
    char line[kBytesPerLine * 2 + 1]{};
    while (size) {
        const unsigned n = size > kBytesPerLine ? kBytesPerLine : size;
        for (unsigned i = 0; i < n; ++i) {
            const unsigned byte = static_cast<unsigned char>(src[i]);
            line[2 * i] = kDigits[byte >> 4];
            line[2 * i + 1] = kDigits[byte & 15];
        }
        line[2 * n] = '\n';
        if (fwrite(line, 1, 2 * n + 1, stdout) != 2 * n + 1) {
            return false;
        }
        src += n;
        size -= n;
    }
    return true;
}

bool Number(const char* value, unsigned limit, unsigned& result) {
    if (!*value || (value[0] == '0' && value[1])) {
        return false;
    }
    result = 0;
    for (; *value; ++value) {
        if (*value < '0' || *value > '9') {
            return false;
        }
        result = result * 10 + static_cast<unsigned>(*value - '0');
        // No overflow. The largest possible previous value is 256 MiB.
        if (result > limit) {
            return false;
        }
    }
    return true;
}

bool Path(const char* path) {
    const char* part = path;
    for (const char* p = path;; ++p) {
        if (*p == '/' || !*p) {
            if (part == p || (p - part == 1 && *part == '.') || (p - part == 2 && !memcmp(part, "..", 2))) {
                return false;
            }
            if (!*p) {
                return true;
            }
            part = p + 1;
        } else if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')
                     || strchr("._+-", *p))) {
            return false;
        }
    }
}

struct Item {
    char path[kMaxPath + 1]{};
    unsigned size = 0;
    char* body = nullptr;

    Item() = default;
    Item(const Item&) = delete;
    Item& operator=(const Item&) = delete;
    ~Item() {
        free(body);
    }

    bool Read(Reader& reader, unsigned remaining, bool hex) {
        char line[512]{};
        if (!reader.Line(line)) {
            return false;
        }
        char* space = strchr(line, ' ');
        if (!space || space - line > kMaxPath || !Number(space + 1, remaining, size)) {
            return false;
        }
        *space = 0;
        if (!Path(line)) {
            return false;
        }
        memcpy(path, line, strlen(line) + 1);
        body = static_cast<char*>(malloc(size ? size : 1));
        if (!body) {
            return false;
        }
        if (hex) {
            return ReadHex(reader, body, size);
        }
        for (unsigned offset = 0; offset < size;) {
            const int n = reader.Read(body + offset, static_cast<int>(size - offset), true);
            if (n <= 0) {
                return false;
            }
            offset += static_cast<unsigned>(n);
        }
        return true;
    }
};

// Large fixed-capacity tables live outside the thread stack. After Load the
// same body pointers are used for both the independent echo and every GET.
struct Store {
    Item items[kMaxItems];
    unsigned count = 0;

    bool Load(Reader& reader) {
        char line[512]{};
        if (!reader.Line(line)) {
            return false;
        }
        const bool hex = !strncmp(line, "NOVAHTTP2 ", 10);
        if ((!hex && strncmp(line, "NOVAHTTP1 ", 10)) || !Number(line + 10, kMaxItems, count) || !count) {
            return false;
        }
        unsigned total = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (!items[i].Read(reader, kMaxBytes - total, hex)) {
                return false;
            }
            for (unsigned j = 0; j < i; ++j) {
                if (!strcmp(items[i].path, items[j].path)) {
                    return false;
                }
            }
            total += items[i].size;
        }
        if (printf("ECHO %u\n", total) < 0) {
            return false;
        }
        for (unsigned i = 0; i < count; ++i) {
            const Item& item = items[i];
            if (hex ? !WriteHex(item.body, item.size) : fwrite(item.body, 1, item.size, stdout) != item.size) {
                return false;
            }
        }
        return fflush(stdout) == 0;
    }
};

char Lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool Equal(const char* a, const char* b) {
    while (*a && Lower(*a) == Lower(*b)) {
        ++a;
        ++b;
    }
    return *a == *b;
}

const char* Type(const char* path) {
    const char* suffix = strrchr(path, '.');
    if (suffix) {
        if (Equal(suffix, ".html")) {
            return "text/html; charset=utf-8";
        }
        if (Equal(suffix, ".js") || Equal(suffix, ".mjs")) {
            return "text/javascript; charset=utf-8";
        }
        if (Equal(suffix, ".wasm")) {
            return "application/wasm";
        }
        if (Equal(suffix, ".json")) {
            return "application/json; charset=utf-8";
        }
        if (Equal(suffix, ".webmanifest")) {
            return "application/manifest+json; charset=utf-8";
        }
    }
    return "application/octet-stream";
}

// One GET per connection. Do not open files or resolve an incoming URL.
const char* Request(char* text, const char* host) {
    char* end = strstr(text, "\r\n");
    if (!end || strncmp(text, "GET /", 5)) {
        return nullptr;
    }
    *end = 0;
    char* version = strchr(text + 5, ' ');
    if (!version || (strcmp(version, " HTTP/1.1") && strcmp(version, " HTTP/1.0"))) {
        return nullptr;
    }
    *version = 0;
    char* query = strchr(text + 5, '?');
    if (query) {
        *query = 0;
    }
    bool matched = false;
    for (char* line = end + 2; *line != '\r'; line = end + 2) {
        end = strstr(line, "\r\n");
        if (!end) {
            return nullptr;
        }
        *end = 0;
        char* value = strchr(line, ':');
        if (!value || value == line || *line == ' ' || *line == '\t') {
            return nullptr;
        }
        *value++ = 0;
        while (*value == ' ' || *value == '\t') {
            ++value;
        }
        if (Equal(line, "Host")) {
            if (matched || strcmp(value, host)) {
                return nullptr;
            }
            matched = true;
        }
    }
    return matched ? (text[5] ? text + 5 : "index.html") : nullptr;
}

struct Client {
    Socket fd = kInvalid;
    uint64_t deadline = 0;
    char* buffer = nullptr;
    int received = 0;
    int header = 0;
    int offset = 0;
    unsigned index = kMaxItems;

    void Reset() {
        if (fd != kInvalid) {
            Close(fd);
            fd = kInvalid;
        }
        received = 0;
        header = 0;
        offset = 0;
        index = kMaxItems;
    }

    bool Read(const Store& store, const char* host) {
        const int n = static_cast<int>(recv(fd, buffer + received, kMaxHeader - received, 0));
        if (n <= 0) {
            return n < 0 && Again();
        }
        deadline = NowMs() + kIdleMs;
        received += n;
        buffer[received] = 0;
        const char* end = strstr(buffer, "\r\n\r\n");
        if (!end) {
            return received < kMaxHeader;
        }
        const char* path = end + 4 == buffer + received ? Request(buffer, host) : nullptr;
        const char* status = "400 Bad Request";
        const char* type = "application/octet-stream";
        unsigned size = 0;
        if (path) {
            status = !strcmp(path, "favicon.ico") ? "204 No Content" : "404 Not Found";
            for (unsigned i = 0; i < store.count; ++i) {
                if (!strcmp(path, store.items[i].path)) {
                    index = i;
                    status = "200 OK";
                    size = store.items[i].size;
                    type = Type(path);
                    break;
                }
            }
        }
        header = snprintf(buffer, kMaxHeader + 1,
                          "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
                          "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                          status, type, size);
        return header > 0 && header <= kMaxHeader;
    }

    bool Write(const Store& store, bool& completed) {
        const Item* item = index < store.count ? &store.items[index] : nullptr;
        const int bytes = item ? static_cast<int>(item->size) : 0;
        const bool body = offset >= header;
        const int left = (body ? header + bytes : header) - offset;
        const char* chunk = body ? item->body + (offset - header) : buffer + offset;
        const int n = static_cast<int>(send(fd, chunk, left < kChunk ? left : kChunk, 0));
        if (n <= 0) {
            return n < 0 && Again();
        }
        deadline = NowMs() + kIdleMs;
        offset += n;
        if (offset == header + bytes) {
            completed = item != nullptr;
            return false;
        }
        return true;
    }
};

bool Serve(Socket listener, const Store& store, Reader& reader, unsigned& sent) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    AddressSize addrSize = sizeof(addr);
    if (!NonBlocking(listener) || bind(listener, reinterpret_cast<sockaddr*>(&addr), addrSize) != 0
        || getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addrSize) != 0
        || listen(listener, kMaxClients) != 0) {
        return false;
    }
    const unsigned port = ntohs(addr.sin_port);
    char host[40]{};
    snprintf(host, sizeof(host), "127.0.0.1:%u", port);
    if (printf("READY %u\n", port) < 0 || fflush(stdout)) {
        return false;
    }

    // Chrome can leave speculative connections idle while other requests finish.
    // A single nonblocking loop keeps the evidence in actual write completion order.
    // Unsent request data stays out of the ELF file-backed sections.
    static char buffers[kMaxClients][kMaxHeader + 1];
    Client clients[kMaxClients];
    for (unsigned i = 0; i < kMaxClients; ++i) {
        clients[i].buffer = buffers[i];
    }
    const uint64_t limit = NowMs() + kLifetimeMs;
    char control[6]{};
    int used = 0;
    bool done = false;
    while (NowMs() < limit) {
        const int n = reader.Read(control + used, 6 - used, false);
        if (n == 0 || n == -1) {
            done = n == 0 && !used;
            break;
        }
        if (n > 0) {
            used += n;
            if (used == 6 || (used == 5 && control[4] != '\r')) {
                done = used == 5 ? !memcmp(control, "STOP\n", 5) : !memcmp(control, "STOP\r\n", 6);
                break;
            }
        }
        PollFd fds[kMaxClients + 1]{};
        fds[0] = {listener, POLLIN, 0};
        unsigned count = 1;
        Client* list[kMaxClients + 1]{};
        Client* slot = nullptr;
        const uint64_t now = NowMs();
        for (Client& client : clients) {
            if (client.fd != kInvalid && now >= client.deadline) {
                client.Reset();
            }
            if (client.fd == kInvalid) {
                slot = &client;
                continue;
            }
            list[count] = &client;
            fds[count++] = {client.fd, static_cast<short>(client.header ? POLLOUT : POLLIN), 0};
        }
        fds[0].events = slot ? POLLIN : 0;
        if (Poll(fds, count) < 0 || (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            break;
        }
        if (slot && (fds[0].revents & POLLIN)) {
            slot->fd = accept(listener, nullptr, nullptr);
            if (slot->fd == kInvalid && !Again()) {
                break;
            }
            if (slot->fd != kInvalid && !NonBlocking(slot->fd)) {
                slot->Reset();
            }
            slot->deadline = NowMs() + kIdleMs;
        }
        for (unsigned i = 1; i < count; ++i) {
            if (!fds[i].revents) {
                continue;
            }
            Client& client = *list[i];
            bool completed = false;
            const bool keep = (fds[i].events & fds[i].revents)
                && (client.header ? client.Write(store, completed) : client.Read(store, host));
            if (completed) {
                if (sent >= kMaxSent || printf("SENT %u\n", client.index) < 0 || fflush(stdout)) {
                    goto cleanup;
                }
                ++sent;
            }
            if (!keep) {
                client.Reset();
            }
        }
    }
cleanup:
    for (Client& client : clients) {
        client.Reset();
    }
    return done;
}

// The helper owns a single load for its whole lifetime. Keep this large table
// off the main stack without requiring function-local dynamic initializer guards.
Store store;

} // namespace

int main() {
#ifdef _WIN32
    WSADATA data{};
    if (_setmode(0, _O_BINARY) < 0 || _setmode(1, _O_BINARY) < 0 || WSAStartup(MAKEWORD(2, 2), &data)) {
        return 1;
    }
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    static Reader reader;
    static char output[kChunk];
    bool ok = false;
    unsigned sent = 0;
    if (setvbuf(stdout, output, _IOFBF, sizeof(output)) == 0 && store.Load(reader)) {
        const Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener != kInvalid) {
            ok = Serve(listener, store, reader, sent);
            Close(listener);
        }
    }
#ifdef _WIN32
    WSACleanup();
#endif
    return ok && printf("DONE %u\n", sent) > 0 && !fflush(stdout) ? 0 : 1;
}
