// Load generator. See bench/SPEC.md.
// Wire format matches client.cpp:
//   request:  [4B len][4B nstr]([4B len][bytes])...
//   response: [4B len][4B status][data]

#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <csignal>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>
#include <deque>
#include <thread>
#include <atomic>
#include <chrono>
#include <algorithm>
#include <random>

using std::chrono::steady_clock;

const size_t k_max_msg = 32 << 20;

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

[[noreturn]] static void die(const char *m) {
    int err = errno;
    fprintf(stderr, "[%d] %s\n", err, m);
    std::exit(1);
}

static void append_bytes(std::vector<uint8_t> &buf, const uint8_t *data, size_t len) {
    buf.insert(buf.end(), data, data + len);
}

static void append_u32(std::vector<uint8_t> &buf, uint32_t v) {
    append_bytes(buf, (const uint8_t *)&v, 4);
}

static std::vector<uint8_t> encode_req(const std::vector<std::string> &cmd) {
    size_t len = 4;
    for (const std::string &s : cmd) {
        len += 4 + s.size();
    }
    if (len > k_max_msg) {
        fprintf(stderr, "request too large\n");
        std::exit(1);
    }

    std::vector<uint8_t> wbuf;
    wbuf.reserve(4 + len);
    append_u32(wbuf, (uint32_t)len);
    append_u32(wbuf, (uint32_t)cmd.size());
    for (const std::string &s : cmd) {
        append_u32(wbuf, (uint32_t)s.size());
        append_bytes(wbuf, (const uint8_t *)s.data(), s.size());
    }
    return wbuf;
}

struct Item {
    std::string key;
    std::string value;
    std::vector<uint8_t> get_req;
    std::vector<uint8_t> set_req;
};

struct Reply {
    uint32_t status = 0;
    const uint8_t *data = nullptr;
    size_t len = 0;
};

static int dial(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        die("socket()");
    }

    int yes = 1;
    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes))) {
        die("setsockopt(TCP_NODELAY)");
    }

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr))) {
        die("connect()");
    }
    return fd;
}

static int32_t read_reply(int fd, std::vector<uint8_t> &buf, Reply &out) {
    uint8_t hdr[4];
    errno = 0;
    if (read_full(fd, hdr, 4)) {
        return -1;
    }

    uint32_t len = 0;
    memcpy(&len, hdr, 4);
    if (len < 4 || len > k_max_msg) {
        fprintf(stderr, "bad response\n");
        std::exit(1);
    }

    buf.resize(len);
    errno = 0;
    if (read_full(fd, buf.data(), len)) {
        return -1;
    }

    memcpy(&out.status, buf.data(), 4);
    out.data = buf.data() + 4;
    out.len = (size_t)len - 4;
    return 0;
}

static void check_response(const Item &item, bool is_get, const Reply &rep) {
    if (is_get) {
        bool match = rep.status == 0
            && rep.len == item.value.size()
            && (rep.len == 0 || memcmp(rep.data, item.value.data(), rep.len) == 0);
        if (!match) {
            fprintf(stderr,
                "mismatch key=%s expected_status=0 got_status=%u expected=%.*s got=%.*s\n",
                item.key.c_str(),
                rep.status,
                (int)item.value.size(), item.value.data(),
                (int)rep.len, rep.len ? (const char *)rep.data : "");
            std::exit(1);
        }
        return;
    }
    if (rep.status != 0) {
        fprintf(stderr, "mismatch key=%s expected_status=0 got_status=%u\n",
            item.key.c_str(), rep.status);
        std::exit(1);
    }
}

struct Shared {
    std::atomic<int> connected{0};
    std::atomic<bool> start{false};
    std::vector<Item> items;
    std::vector<std::vector<uint64_t>> latencies;
    std::vector<steady_clock::time_point> done_at;
    std::vector<uint64_t> thread_ops;
    int depth = 1;
    int port = 1234;
    double get_ratio = 0.9;
};

struct Outstanding {
    uint32_t key;
    bool is_get;
};

static void worker(Shared *shared, int index) {
    uint64_t nops = shared->thread_ops[(size_t)index];
    std::vector<uint64_t> &lats = shared->latencies[(size_t)index];
    lats.reserve((size_t)nops);

    int fd = dial(shared->port);
    shared->connected.fetch_add(1, std::memory_order_release);
    while (!shared->start.load(std::memory_order_acquire)) {
    }

    std::mt19937 rng(static_cast<std::mt19937::result_type>(index));
    std::uniform_real_distribution<double> coin(0.0, 1.0);
    std::uniform_int_distribution<int> key_pick(0, (int)shared->items.size() - 1);

    std::deque<steady_clock::time_point> sent_at;
    std::deque<Outstanding> outstanding;
    std::vector<uint8_t> rbuf;
    uint64_t nsent = 0;
    uint64_t ndone = 0;

    while (ndone < nops) {
        while (nsent < nops && (nsent - ndone) < (uint64_t)shared->depth) {
            int key_i = key_pick(rng);
            bool is_get = coin(rng) < shared->get_ratio;
            const Item &item = shared->items[(size_t)key_i];
            const std::vector<uint8_t> &req = is_get ? item.get_req : item.set_req;

            sent_at.push_back(steady_clock::now());
            outstanding.push_back(Outstanding{(uint32_t)key_i, is_get});
            if (write_all(fd, req.data(), req.size())) {
                die("write()");
            }
            nsent++;
        }

        Outstanding op = outstanding.front();
        steady_clock::time_point sent_tp = sent_at.front();
        Reply rep;
        if (read_reply(fd, rbuf, rep)) {
            die(errno == 0 ? "EOF" : "read()");
        }
        uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
            steady_clock::now() - sent_tp).count();
        lats.push_back(ns);
        sent_at.pop_front();
        outstanding.pop_front();
        check_response(shared->items[op.key], op.is_get, rep);
        ndone++;
    }

    shared->done_at[(size_t)index] = steady_clock::now();
    close(fd);
}

static void preload(const std::vector<Item> &items, int port) {
    int fd = dial(port);
    std::vector<uint8_t> rbuf;
    for (const Item &item : items) {
        if (write_all(fd, item.set_req.data(), item.set_req.size())) {
            die("write()");
        }
        Reply rep;
        if (read_reply(fd, rbuf, rep)) {
            die(errno == 0 ? "EOF" : "read()");
        }
        check_response(item, false, rep);
    }
    close(fd);
}

static uint64_t ops_for_thread(uint64_t total, int nclients, int index) {
    uint64_t n = (uint64_t)nclients;
    uint64_t base = total / n;
    uint64_t extra = total % n;
    if ((uint64_t)index < extra) {
        return base + 1;
    }
    return base;
}

static uint64_t percentile(const std::vector<uint64_t> &samples, double p) {
    size_t n = samples.size();
    size_t idx = (size_t)(p * (n - 1));
    return samples[idx];
}

static int parse_int(const char *s, const char *flag) {
    char *end = nullptr;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end != '\0') {
        fprintf(stderr, "bad integer for %s\n", flag);
        std::exit(1);
    }
    return (int)v;
}

static uint64_t parse_u64(const char *s, const char *flag) {
    if (s[0] == '-' || s[0] == '\0') {
        fprintf(stderr, "bad integer for %s\n", flag);
        std::exit(1);
    }
    char *end = nullptr;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno || end == s || *end != '\0') {
        fprintf(stderr, "bad integer for %s\n", flag);
        std::exit(1);
    }
    return (uint64_t)v;
}

static double parse_f64(const char *s, const char *flag) {
    char *end = nullptr;
    errno = 0;
    double v = strtod(s, &end);
    if (errno || end == s || *end != '\0') {
        fprintf(stderr, "bad number for %s\n", flag);
        std::exit(1);
    }
    return v;
}

static const char *need_arg(int &i, int argc, char **argv) {
    if (i + 1 >= argc) {
        fprintf(stderr, "missing value for %s\n", argv[i]);
        std::exit(1);
    }
    i++;
    return argv[i];
}

int main(int argc, char **argv) {
    int clients = 1;
    int depth = 1;
    uint64_t ops = 100000;
    int keys = 10000;
    int value_size = 32;
    double get_ratio = 0.9;
    int port = 1234;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--clients") == 0) {
            clients = parse_int(need_arg(i, argc, argv), a);
        } else if (strcmp(a, "--depth") == 0) {
            depth = parse_int(need_arg(i, argc, argv), a);
        } else if (strcmp(a, "--ops") == 0) {
            ops = parse_u64(need_arg(i, argc, argv), a);
        } else if (strcmp(a, "--keys") == 0) {
            keys = parse_int(need_arg(i, argc, argv), a);
        } else if (strcmp(a, "--value-size") == 0) {
            value_size = parse_int(need_arg(i, argc, argv), a);
        } else if (strcmp(a, "--get-ratio") == 0) {
            get_ratio = parse_f64(need_arg(i, argc, argv), a);
        } else if (strcmp(a, "--port") == 0) {
            port = parse_int(need_arg(i, argc, argv), a);
        } else {
            fprintf(stderr, "unknown flag %s\n", a);
            std::exit(1);
        }
    }

    if (clients < 1 || depth < 1 || keys < 1 || value_size < 0 || port < 1 || port > 65535) {
        fprintf(stderr, "invalid arguments\n");
        std::exit(1);
    }
    if (get_ratio < 0.0 || get_ratio > 1.0) {
        fprintf(stderr, "get-ratio must be between 0 and 1\n");
        std::exit(1);
    }

    if (std::signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        die("signal()");
    }

    Shared shared;
    shared.depth = depth;
    shared.port = port;
    shared.get_ratio = get_ratio;
    shared.items.resize((size_t)keys);
    for (int i = 0; i < keys; i++) {
        Item &item = shared.items[(size_t)i];
        item.key = "key:" + std::to_string(i);
        char fill = static_cast<char>('a' + (i % 26));
        item.value.assign((size_t)value_size, fill);
        item.get_req = encode_req({"get", item.key});
        item.set_req = encode_req({"set", item.key, item.value});
    }

    preload(shared.items, port);

    shared.latencies.resize((size_t)clients);
    shared.done_at.resize((size_t)clients);
    shared.thread_ops.resize((size_t)clients);
    for (int i = 0; i < clients; i++) {
        shared.thread_ops[(size_t)i] = ops_for_thread(ops, clients, i);
    }

    std::vector<std::thread> threads;
    threads.reserve((size_t)clients);
    for (int i = 0; i < clients; i++) {
        threads.emplace_back(worker, &shared, i);
    }

    while (shared.connected.load(std::memory_order_acquire) < clients) {
    }
    auto t0 = steady_clock::now();
    shared.start.store(true, std::memory_order_release);

    for (std::thread &t : threads) {
        t.join();
    }
    auto t_last = *std::max_element(shared.done_at.begin(), shared.done_at.end());

    std::vector<uint64_t> all;
    size_t keep = 0;
    for (int i = 0; i < clients; i++) {
        const std::vector<uint64_t> &lats = shared.latencies[(size_t)i];
        assert(lats.size() == (size_t)shared.thread_ops[(size_t)i]);
        keep += lats.size() - lats.size() / 10;
    }
    all.reserve(keep);
    for (int i = 0; i < clients; i++) {
        const std::vector<uint64_t> &lats = shared.latencies[(size_t)i];
        size_t drop = lats.size() / 10;
        all.insert(all.end(), lats.begin() + drop, lats.end());
    }
    std::sort(all.begin(), all.end());

    double seconds = std::chrono::duration<double>(t_last - t0).count();
    double ops_per_sec = seconds > 0.0 ? (double)ops / seconds : 0.0;
    double p50_us = 0.0;
    double p99_us = 0.0;
    double p999_us = 0.0;
    if (!all.empty()) {
        p50_us = (double)percentile(all, 0.5) / 1000.0;
        p99_us = (double)percentile(all, 0.99) / 1000.0;
        p999_us = (double)percentile(all, 0.999) / 1000.0;
    }

    printf("%d,%d,%llu,%.2f,%.3f,%.3f,%.3f\n",
        clients,
        depth,
        (unsigned long long)ops,
        ops_per_sec,
        p50_us,
        p99_us,
        p999_us);
    return 0;
}
