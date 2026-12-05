/*
TCP client which will write something, read back from the server, then close conn

------------------- client --------------------------------
every message is [4-byte length][body].

------------------- event loop --------------------------------
pipelining test: send ALL requests first, then read all responses
includes a 32MB message to force many partial reads/writes on the server
buffers moved to std::vector (heap)
blocking read_full/write_all are fine here, client talks to one server

------------------- key-value --------------------------------
command comes from the command line: ./client set k v
request body:       [nstr][len][str1][len][str2]...
response body:      [status][data]  0 OK, 1 ERR, 2 NX
one command per run, prints "[status] data"
*/

#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

// largest message body we accept
const size_t k_max_msg = 32 << 20;

static void msg(const char *m) { fprintf(stderr, "%s\n", m); }

static void die(const char *m)
{
    int err = errno;
    fprintf(stderr, "[%d] %s\n", err, m);
    abort();
}

// keep calling read() until exactly n bytes have arrived
static int32_t read_full(int fd, uint8_t *buf, size_t n) {
    while (n > 0) {
        ssize_t rv = read(fd, buf, n);
        if (rv <= 0) {
            return -1;
        }
        assert((size_t)rv <= n);
        n -= (size_t)rv;
        buf += rv;
    }
    return 0;
}

// keep calling write() until all n bytes are sent
static int32_t write_all(int fd, const uint8_t *buf, size_t n) {
    while (n > 0) {
        ssize_t rv = write(fd, buf, n);
        if (rv <= 0) {
            return -1;
        }
        assert((size_t)rv <= n);
        n -= (size_t)rv;
        buf += rv;
    }
    return 0;
}

static void buf_append(std::vector<uint8_t> &buf, const uint8_t *data, size_t len) {
    buf.insert(buf.end(), data, data + len);
}

static void buf_append_u32(std::vector<uint8_t> &buf, uint32_t v) {
    buf_append(buf, (const uint8_t *)&v, 4);
}

// send one framed request
static int32_t send_req(int fd, const std::vector<std::string> &cmd) {
    size_t len = 4;
    for (const std::string &s : cmd) {
        len += 4 + s.size();
    }
    if (len > k_max_msg) {
        return -1;
    }

    std::vector<uint8_t> wbuf;
    buf_append_u32(wbuf, (uint32_t)len);
    buf_append_u32(wbuf, (uint32_t)cmd.size());
    for (const std::string &s : cmd) {
        buf_append_u32(wbuf, (uint32_t)s.size());
        buf_append(wbuf, (const uint8_t *)s.data(), s.size());
    }
    return write_all(fd, wbuf.data(), wbuf.size());
}

// read and print one framed response
static int32_t read_res(int fd) {
    std::vector<uint8_t> rbuf(4);

    // header
    errno = 0;
    int32_t err = read_full(fd, rbuf.data(), 4);
    if (err) {
        msg(errno == 0 ? "EOF" : "read() error");
        return err;
    }
    uint32_t len = 0;
    memcpy(&len, rbuf.data(), 4);
    if (len > k_max_msg) {
        msg("too long");
        return -1;
    }

    // one len bytes of body
    rbuf.resize(4 + len);
    err = read_full(fd, &rbuf[4], len);
    if (err) {
        msg("read() error");
        return err;
    }

    if (len < 4) {
        msg("bad response");
        return -1;
    }

    uint32_t status = 0;
    memcpy(&status, &rbuf[4], 4);

    printf("server says: [%u] %.*s\n", status, (int)(len - 4), (const char *)&rbuf[8]);
    return 0;
}

int main(int argc, char **argv) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { die("socket()"); }
    
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(1234);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);       // 127.0.0.1
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr))) { die("connect()"); }

    std::vector<std::string> cmd;
    for (int i = 1; i < argc; ++i) {
        cmd.push_back(argv[i]);
    }

    if (send_req(fd, cmd) == 0) {
        read_res(fd);
    }

    close(fd);
    return 0;
}