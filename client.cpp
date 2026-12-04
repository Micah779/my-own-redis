/*
TCP client which will write something, read back from the server, then close conn

------------------- client phase 2 --------------------------------
every message is [4-byte length][body].

------------------- client phase 3 event loop --------------------------------
pipelining test: send ALL requests first, then read all responses
includes a 32MB message to force many partial reads/writes on the server
buffers moved to std::vector (heap)
blocking read_full/write_all are fine here, client talks to one server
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

// send one framed request
static int32_t send_req(int fd, const uint8_t *text, size_t len) {
    if (len > k_max_msg) {
        return -1;
    }
    std::vector<uint8_t> wbuf;
    uint32_t len32 = (uint32_t)len;
    buf_append(wbuf, (const uint8_t *)&len32, 4);
    buf_append(wbuf, text, len);
    return write_all(fd, wbuf.data(), wbuf.size());
}

// read and print one framed response
static int32_t read_res(int fd) {
    std::vector<uint8_t> rbuf;
    rbuf.resize(4);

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

    // print at most 100 characters so 32Mb doesnt show in terminal
    printf("len:%u data:%.*s\n", len, (int)(len < 100 ? len : 100), (const char *)&rbuf[4]);
    return 0;
}

int main() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { die("socket()"); }
    
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(1234);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);       // 127.0.0.1
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr))) { die("connect()"); }

    std::vector<std::string> query_list = {
        "hello1", "hello2", "hello3",
        std::string(k_max_msg, 'z'),
        "hello5",
    };

    // send everything
    bool ok = true;
    for (const std::string &s : query_list) {
        if (send_req(fd, (const uint8_t *)s.data(), s.size())) {
            ok = false;
            break;
        }
    }

    // read responses
    if (ok) {
        for (size_t i = 0; i < query_list.size(); ++i) {
            if (read_res(fd)) {
                break;
            }
        }
    }

    close(fd);
    return 0;
}