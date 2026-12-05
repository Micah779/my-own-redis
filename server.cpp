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

------------------- event loop improved --------------------------------
pipelining: client sends many requests before reading any responses
one read() can bring in several requests so loop try_one_request()
no complete request is left. only consume the bytes of the request
waiting for n bytes works

in request-reponse the socket is almost always writable right after
a request arrives, so call handle_write() immediately instead of
waiting a whole poll() round. saves on syscall per response.

better buffer. vector erase from front moves all remaining data = O(n)
per consume, O(n^2) with many pipelined requests. replaced with buffer

buffer_begin --- data_begin --- data_end --- buffer_end

------------------- key-value server --------------------------------
server now stores data instead of echoing it back. commands: get, set, del

request body:     [nstr][len][str1][len][str2]...[len][strn]
response body:    [status][data]   status: 0 OK, 1 ERR, 2 NX

no delimeters becuase htey could show up in the message (data)
length-prefix every string instead of the delimeter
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
#include <string>
#include <map>

// largest message body we accept
const size_t k_max_msg = 32 << 20;

// largest amount of strings in one message
const size_t k_max_args = 200 * 1000;

// response status codes
enum {
    RES_OK = 0,
    RES_ERR = 1,
    RES_NX = 2,
};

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

// byte buffer where consuming from the front is O(1)
struct Buffer {
    uint8_t *buffer_begin = nullptr;
    uint8_t *buffer_end = nullptr;
    uint8_t *data_begin = nullptr;
    uint8_t *data_end = nullptr;

    Buffer() = default;
    ~Buffer() { free(buffer_begin); }
    Buffer(const Buffer &) = delete;
    Buffer &operator=(const Buffer &) = delete;
};

// how many bytes of valid data
static size_t buf_size(const Buffer *buf) {
    return (size_t)(buf->data_end - buf->data_begin);
}

// pointer to the first valid byte
static uint8_t *buf_data(Buffer *buf) {
    return buf->data_begin;
}

// add to back
static void buf_append(Buffer *buf, const uint8_t *data, size_t len) {
    if (len == 0) {
        return;
    }
    size_t free_back = (size_t)(buf->buffer_end - buf->data_end);
    if (len > free_back) {
        size_t size = buf_size(buf);
        size_t cap = (size_t)(buf->buffer_end - buf->buffer_begin);
        if (size + len <= cap / 2) {
            // slide data to the front
            memmove(buf->buffer_begin, buf->data_begin, size);
        } else {
            // grow to at least double to make space
            size_t new_cap = cap * 2;
            if (new_cap < size + len) {
                new_cap = size + len;
            }
            uint8_t *mem = (uint8_t *)malloc(new_cap);
            if (!mem) {
                die("malloc()");
            }
            if (size > 0) {
                memcpy(mem, buf->data_begin, size);
            }
            free(buf->buffer_begin);
            buf->buffer_begin = mem;
            buf->buffer_end = mem + new_cap;
        }
        buf->data_begin = buf->buffer_begin;
        buf->data_end = buf->buffer_begin + size;
    }
    memcpy(buf->data_end, data, len);
    buf->data_end += len;
}

// remove from the front
static void buf_consume(Buffer *buf, size_t n) {
    assert(n <= buf_size(buf));
    buf->data_begin += n;
    if (buf->data_begin == buf->data_end) {
        // reset to the front so allocation is free again
        buf->data_begin = buf->buffer_begin;
        buf->data_end = buf->buffer_begin;
    }
}

// per client notepad for tracking
struct Conn {
    int fd = -1;
    bool want_read = false;                                        // ask poll() when ther is data
    bool want_write = false;                                       // ask poll() when it can right
    bool want_close = false;                                       // say, destroy connection
    Buffer incoming;
    Buffer outgoing;                                               // response, not yet sent
};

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
    fprintf(stderr, "new client from %u.%u.%u.%u:%u\n",
        ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24,
        ntohs(client_addr.sin_port));
    
    fd_set_nonblock(connfd);

    Conn *conn = new Conn();
    conn->fd = connfd;
    conn->want_read = true; // new clients first move is sending a request
    return conn;
}

// read 4 byte little endian integer and move forward
static bool read_u32(const uint8_t *&cur, const uint8_t *end, uint32_t &out) {
    if ((size_t)(end - cur) < 4) {
        return false;
    }
    memcpy(&out, cur, 4);
    cur += 4;
    return true;
}

// read n bytes as a string and advance the cursor
static bool read_str(const uint8_t *&cur, const uint8_t *end, size_t n, std::string &out) {
    if ((size_t)(end - cur) < n) {
        return false;
    }
    out.assign(cur, cur + n);
    cur += n;
    return true;
}

// request body
static int32_t parse_req(const uint8_t *data, size_t size, std::vector<std::string> &out) {
    const uint8_t *end = data + size;
    uint32_t nstr = 0;
    if (!read_u32(data, end, nstr)) {
        return -1;
    }
    if (nstr > k_max_args) {
        return -1;                                          // safety limit
    }
    while (out.size() < nstr) {
        uint32_t len = 0;
        if (!read_u32(data, end, len)) {
            return -1;
        }
        out.push_back(std::string());
        if (!read_str(data, end, len, out.back())) {
            return -1;
        }
    }
    if (data != end) {
        return -1;                                         // trailing garbage
    }
    return 0;
}

// response
struct Response {
    uint32_t status = RES_OK;
    std::vector<uint8_t> data;
};

// placeholder key:value store
static std::map<std::string, std::string> g_data;

// frame the response [4 byte len][4 byte status][data]
static void do_request(std::vector<std::string> &cmd, Response &out) {
    if (cmd.size() == 2 && cmd[0] == "get") {
        auto it = g_data.find(cmd[1]);
        if (it == g_data.end()) {
            out.status = RES_NX;                            // not found
            return;
        }
        const std::string &val = it->second;
        out.data.assign(val.begin(), val.end());
    } else if (cmd.size() == 3 && cmd[0] == "set") {
        g_data[cmd[1]].swap(cmd[2]);                        // move the value in, no copy
    } else if (cmd.size() == 2 && cmd[0] == "del") {
        g_data.erase(cmd[1]);
    } else {
        out.status = RES_ERR;                               // unrecognized command
    }
}

// process one request if a complete one is in the buffer
// returns false if we need to wait for more data (not error)
static void make_response(const Response &resp, Buffer *out) {
    uint32_t resp_len = 4 + (uint32_t)resp.data.size();
    buf_append(out, (const uint8_t *)&resp_len, 4);
    buf_append(out, (const uint8_t *)&resp.status, 4);
    buf_append(out, resp.data.data(), resp.data.size());
}

// process request if a complete on is in the buffer
static bool try_one_request(Conn *conn) {
    if (buf_size(&conn->incoming) < 4) {
        return false;
    }
    uint32_t len = 0;
    memcpy(&len, buf_data(&conn->incoming), 4);
    if (len > k_max_msg) {
        msg("too long");
        conn->want_close = true;
        return false;
    }
    if (4 + len > buf_size(&conn->incoming)) {
        return false;                                               // body not here yet
    }
    const uint8_t *request = buf_data(&conn->incoming) + 4;

    // 1. parse the request into a list of strings
    std::vector<std::string> cmd;
    if (parse_req(request, len, cmd) < 0) {
        msg("bad request");
        conn->want_close = true;
        return false;
    }

    // 2. run it
    Response resp;
    do_request(cmd, resp);

    // 3. frame response into outgoing buffer
    make_response(resp, &conn->outgoing);

    buf_consume(&conn->incoming, 4 + len);
    return true;
}

// socket is writable: send as much of outgoing as the kernel will take
static void handle_write(Conn *conn) {
    assert(buf_size(&conn->outgoing) > 0);
    ssize_t rv = write(conn->fd, buf_data(&conn->outgoing), buf_size(&conn->outgoing));
    if (rv < 0 && errno == EAGAIN) {
        return;                                     // not actually ready
    }
    if (rv < 0) {
        msg_errno("write() error");
        conn->want_close = true;
        return;
    }

    buf_consume(&conn->outgoing, (size_t)rv);        // drop what was sent

    if (buf_size(&conn->outgoing) == 0) {               // all sent, back to reading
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
        msg(buf_size(&conn->incoming) == 0 ? "client closed" : "unexpected EOF");
        conn->want_close = true;
        return;
    }

    buf_append(&conn->incoming, buf, (size_t)rv);

    // process every complete request
    while (try_one_request(conn)) {}

    if (buf_size(&conn->outgoing)  > 0) {                                              // switch to writing
        conn->want_read = false;
        conn->want_write = true;
        // optimistic write
        return handle_write(conn);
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