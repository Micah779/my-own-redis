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
*/

#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

static void msg(const char *m) { fprintf(stderr, "%s\n", m); }

static void die(const char *m) {
    int err = errno;
    fprintf(stderr, "[%d] %s\n", err, m);
    abort();
}

// read/write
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
    addr.sin_addr.s_addr = htonl(0);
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

        do_something(connfd);
        close(connfd);
    }
}