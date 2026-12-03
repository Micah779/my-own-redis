// TCP client which will write something, read back from the server, then close conn

#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>

static void die(const char *m)
{
    int err = errno;
    fprintf(stderr, "[%d] %s\n", err, m);
    abort();
}

int main() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { die("socket()"); }
    
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(1234);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr))) { die("connect()"); }

    char msg[] = "hello";
    write(fd, msg, strlen(msg));

    char rbuf[64] = {};
    ssize_t n = read(fd, rbuf, sizeof(rbuf) - 1);
    if (n < 0) { die("read"); }

    std::cout << "server says: " << rbuf << std::endl;
    close(fd);
    return 0;
}