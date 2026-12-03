/*
TCP server to read data from the clientand write a response
let handle = fd
psuedocode:

handle = socket()
bind(handle, address)
listen(handle)
while True:
    connected_handle = accept(handle)
    do_something_with(connected_handle)
    close(connected_handle)

<sys/socket.h> gives us socket(), AF_INET, SOCK_STREAM
<unistd.h> give close()

AF_INET is for IPv4
SOCK_STREAM is for TCP, use SOCK_DGRAM for UDP
third argement for obtaining a handle socket() is 0, we do not use it
these three arguments determine the socket protocol.
IPv4 + TCP
IPv6 + TCP
IPv4 + UDP
IPv6 + UDP

SO_REUSEADDR socket option stet to 1 lets a server program bind to the same
IP:port it was using after a restart. enable for all listening sockets.

binding to an address:
struct sockaddr_in holds an IPv4:port pair stored as big-endian numbers convereted
by htons() and htonl() e.g. 1.2.3.4 is represtend by htonl(0x01020304).


------------------- server phase 2 --------------------------------
before the server/client relationship was like two people passing notes through
a tube. TCP is the tube, and i had a continous stream of letters going through
no gaps between the letters.

since "hello" is short it all arrived at once. with a larger message ther is no
guarentee, since the reciver cannot tell when one message endds and the next starts.
a single read() might hand the reciever half a messagae or one and a half messages.
(think of a message like a word in a setance being communicated)

now im workinog on fixing that issue by agreeing on a simple rule for every message.
- first send 4 bytes that say how long the message is
- then send the message itself
that way we known when one message starts and ends, this size is our delimeter
this is called length-prefixed framing
the length is 4 bytes then we have our message then 4 byte length again and so on.

other changes:
- read() and write() can handle fewer bytes so im writing helpers to loop
until the full amount of the message has been read/written.
- allow for more than one request per connection

this is not exactly the Redis protocol yet, but its closer.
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

// largest message body we accept
const size_t k_max_msg = 4096;

static void msg(const char *m) { fprintf(stderr, "%s\n", m); }

static void die(const char *m) {
    int err = errno;
    fprintf(stderr, "[%d] %s\n", err, m);
    abort();
}

// keep calling read() until exactly n bytes have arrived
static int32_t read_full(int fd, char *buf, size_t n) {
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
static int32_t write_all(int fd, const char *buf, size_t n) {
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


/*
static void do_something(int connfd)
{
    char rbuf[64] = {};
    ssize_t n = read(connfd, rbuf, sizeof(rbuf) - 1);
    if (n < 0) {
        msg("read() error");
        return;
    }

    std::cout << "client says: " << rbuf << std::endl;

    char wbuf[] = "world";
    write(connfd, wbuf, strlen(wbuf));
}
*/

static int32_t one_request(int connfd) {
    char rbuf[4 + k_max_msg];
    errno = 0;
    int32_t err = read_full(connfd, rbuf, 4);              // read the 4 byte header
    if (err) {
        msg(errno == 0 ? "EOF" : "read() error");
        return err;
    }

    uint32_t len = 0;
    memcpy(&len, rbuf, 4);                                 // header -> integer
    if (len > k_max_msg) {                                 // dont trust the client
        msg("too long");
        return -1;
    }

    err = read_full(connfd, &rbuf[4], len);                // read exactly len body bytes
    if (err) {
        msg("read() error");
        return err;
    }
    printf("client says: %.*s\n", (int)len, &rbuf[4]);

    const char reply[] = "world";
    char wbuf[4 + sizeof(reply)];
    len = (uint32_t)strlen(reply);
    memcpy(wbuf, &len, 4);
    memcpy(&wbuf[4], reply, len);
    return write_all(connfd, wbuf, 4 + len);
}

int main() {
    // obtain a socket handle
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { die("socket()"); }

    // setting socket options for the OS
    int val = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &val, sizeof(val));

    // binding wildcard address 0.0.0.0:1234, a parameter for listen()
    // port 1234
    // wildcard IP 0.0.0.0
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(1234);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr))) { die("bind()"); }

    // create the socket using listen()
    if (listen(fd, SOMAXCONN)) { die("listen()"); }

    // server enters loop to accept and process connections
    while (true)
    {
        // accept
        struct sockaddr_in client_addr = {};
        socklen_t addrlen = sizeof(client_addr);
        int connfd = accept(fd, (struct sockaddr *)&client_addr, &addrlen);
        if (connfd < 0) { continue; }

        // serve this one clinet until it hangs up or misbehaves
        while (true) {
            int32_t err = one_request(connfd);
            if (err) { break; }
        }
        close(connfd);
    }
}