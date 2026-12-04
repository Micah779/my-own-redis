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

------------------- phase 3 concurrent io --------------------------------
currently the server blocks. read() waits on client so every other
client is stuck.

option 1: thread per connection
- simple, each thread can block wihtout hurting others
- cost memory per thread (stack)
- fine for low connection counts

option 2: event loop
- kernel already buffers socket data, so read/write are just copies
- slow part is waiting, so wait on ALL socets at once instead
- needs: readiness poll(), non-blocking reads, non-blocking writes

readiness APIs looked into:
- poll() : simple
- select() : not efficient 1024 fd cap
- epoll() : linux, scalable, not for disk files
- kqueue : BSD/macOS version of epoll() sort of
- thread pool or io_uring for disk files

------------------- phase 4 event loop --------------------------------
the codes position can not remember progress (we never wait inside a function),
so each connection gets a Conn struct holding its state:
- incoming: bytes received but not yet processed (maybe half a request)
- outgoing: response bytes not yet sent
- want_read / want_write / want_close: what to ask poll() for

the infinite loop:
1. build poll_args : listening socket + one entry per connection
2. poll() blocks until something is ready
3. listening socket ready -> accept a new Conn
4. conn readable          -> one read(), append to incoming, parse full request
5. conn writable          -> one write(), drop what was sent
6. error or want_close    -> close + delete

parsing hasto handle incomplete data: if the full message isnt in incoming,
return false and wait for more bytes (not an error). server now echoes the
request back. k_max_msg raised to 32MB (out of the stack)

- buf_consume erases from the front of a vector = O(n) remove
- rebuilding poll_args every iteration = O(connections), epoll/kqueue fixes this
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
#include <fcntl.h>
#include <poll.h>
#include <vector>

// largest message body we accept
const size_t k_max_msg = 32 << 20;

static void msg(const char *m) { fprintf(stderr, "%s\n", m); }

static void msg_errno(const char *m) {
    fprintf(stderr, "[errno:%d] %s\n", errno, m);
}

static void die(const char *m) {
    int err = errno;
    fprintf(stderr, "[%d] %s\n", err, m);
    abort();
}

// make read/write/accept on this fd return immediately instead of waiting
static void fd_set_nonblock(int fd) {
    errno = 0;
    int flags = fcntl(fd, F_GETFL, 0);
    if (errno) {
        die("fcntl error");
        return;
    }
    flags |= O_NONBLOCK;
    errno = 0;
    (void)fcntl(fd, F_SETFL, flags);
    if (errno) {
        die("fcntl error");
    }
}

// per client notepad for tracking
struct Conn {
    int fd = -1;
    bool want_read = false;                                        // ask poll() when ther is data
    bool want_write = false;                                       // ask poll() when it can right
    bool want_close = false;                                       // say, destroy connection
    std::vector<uint8_t> incoming;                                 // recieved, not yet processed
    std::vector<uint8_t> outgoing;                                 // response, not yet sent
};

// add to back
static void buf_append(std::vector<uint8_t> &buf, const uint8_t *data, size_t len) {
    buf.insert(buf.end(), data, data + len);
}

// remove from the front
static void buf_consume(std::vector<uint8_t> &buf, size_t n) {
    buf.erase(buf.begin(), buf.begin() + n);
}

// listening socket is ready: accept the new clinet
static Conn *handle_accept(int fd) {
    struct sockaddr_in client_addr = {};
    socklen_t addrlen = sizeof(client_addr);
    int connfd = accept(fd, (struct sockaddr *)&client_addr, &addrlen);
    if (connfd < 0) {
        msg_errno("accept() error");
        return nullptr;
    }

    // s_addr is big endian so first octet sits in the lowest byte
    uint32_t ip = client_addr.sin_addr.s_addr;
    fprintf(stderr, "new client form %u.%u.%u.%u:%u\n",
        ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24,
        ntohs(client_addr.sin_port));
    
    fd_set_nonblock(connfd);

    Conn *conn = new Conn();
    conn->fd = connfd;
    conn->want_read = true; // new clients first move is sending a request
    return conn;
}

// process request if a complete on is in the buffer
static bool try_one_request(Conn *conn) {
    if (conn->incoming.size() < 4) {
        return false;
    }
    uint32_t len = 0;
    memcpy(&len, conn->incoming.data(), 4);
    if (len > k_max_msg) {
        msg("too long");
        conn->want_close = true;
        return false;
    }
    if (4 + len > conn->incoming.size()) {
        return false;                                               // body not here yet
    }
    const uint8_t *request = &conn->incoming[4];

    printf("client says: len:%u data:%.*s\n",
        len, (int)(len < 100 ? len : 100), (const char *)request);

    // echo the request back with the same framing
    buf_append(conn->outgoing, (const uint8_t *)&len, 4);
    buf_append(conn->outgoing, request, len);

    buf_consume(conn->incoming, 4 + len);                           // done with this request
    return true;
}

// socket is writable: send as much of outgoing as the kernel will take
static void handle_write(Conn *conn) {
    assert(conn->outgoing.size() > 0);
    ssize_t rv = write(conn->fd, conn->outgoing.data(), conn->outgoing.size());
    if (rv < 0 && errno == EAGAIN) {
        return;                                     // not actually ready
    }
    if (rv < 0) {
        msg_errno("write() error");
        conn->want_close = true;
        return;
    }

    buf_consume(conn->outgoing, (size_t)rv);        // drop what was sent

    if (conn->outgoing.size() == 0) {               // all sent, back to reading
        conn->want_read = true;
        conn->want_write = false;
    }
}

// socket is readable: take whatever arrived and process complete requests
static void handle_read(Conn *conn) {
    uint8_t buf[64 * 1024];
    ssize_t rv = read(conn->fd, buf, sizeof(buf));
    if (rv < 0 && errno == EAGAIN) {
        return;                                                                     // not actually ready
    }
    if (rv < 0) {
        msg_errno("read() error");
        conn->want_close = true;
        return;
    }
    if (rv == 0) {                                                                 // client hung up
        msg(conn->incoming.size() == 0 ? "client closed" : "unexpected EOF");
        conn->want_close = true;
        return;
    }

    buf_append(conn->incoming, buf, (size_t)rv);

    // process every complete request
    while (try_one_request(conn)) {}

    if (conn->outgoing.size() > 0) {                                              // switch to writing
        conn->want_read = false;
        conn->want_write = true;
    }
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

    // non blocking so accept() can never freeze the loop
    fd_set_nonblock(fd);

    // create the socket using listen()
    if (listen(fd, SOMAXCONN)) { die("listen()"); }

    std::vector<Conn *> fd2conn;
    std::vector<struct pollfd> poll_args;

    // the event loop
    while (true)
    {
        // build the list of fds to watch
        poll_args.clear();
        struct pollfd pfd = {fd, POLLIN, 0};
        poll_args.push_back(pfd);
        for (Conn *conn : fd2conn) {
            if (!conn) { continue; }
            struct pollfd pfd = { conn->fd, POLLERR, 0 };
            if (conn->want_read) { pfd.events |= POLLIN; }
            if (conn->want_write) { pfd.events |= POLLOUT; }
            poll_args.push_back(pfd);
        }

        // wait until something is ready
        int rv = poll(poll_args.data(), (nfds_t)poll_args.size(), -1);
        if (rv < 0 && errno == EINTR) { continue; }
        if (rv < 0) { die("poll"); }

        // new connection
        if (poll_args[0].revents) {
            if (Conn *conn = handle_accept(fd)) {
                if (fd2conn.size() <= (size_t)conn->fd) {
                    fd2conn.resize(conn->fd + 1);
                }
                assert(!fd2conn[conn->fd]);
                fd2conn[conn->fd] = conn;
            }
        }

        // handle ready connections
        for (size_t i = 1; i < poll_args.size(); ++i) {
            uint32_t ready = poll_args[i].revents;
            if (ready == 0) { continue; }

            Conn *conn = fd2conn[poll_args[i].fd];
            if (ready & POLLIN) {
                assert(conn->want_read);
                handle_read(conn);
            }
            if (ready & POLLOUT) {
                assert(conn->want_write);
                handle_write(conn);
            }

            // close on error or request
            if ((ready & POLLERR) || conn->want_close) {
                (void)close(conn->fd);
                fd2conn[conn->fd] = nullptr;
                delete conn;
            }
        }
    }
}