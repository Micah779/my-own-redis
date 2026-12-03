// creating a listening socket & connection socket
// fd aka handle an opaque integer

int fd = socket();
bind(fd, address);
listen(fd);
while (true):
    conn_fd = accept(fd);
    do_something_with(conn_fd);
    close(conn_fd);

// connect from a client

int fd = socket();
connect(fd, address);
do_something_with(fd);
close(fd);