#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#ifndef SO_REUSEPORT
#define SO_REUSEPORT 15
#endif

// --------- DATA STRUCTURES ----------
#pragma pack(push, 1)

// File header structure
typedef struct {
    char     magic[8];
    uint64_t file_size;
    uint64_t htab_capacity;
    uint64_t record_count;
    uint64_t htab_offset;
    uint64_t records_offset;
    uint64_t strings_offset;
} FileHeader;

// Hash table slot
typedef struct {
    uint64_t offset;
    uint16_t isbn_len;
} HSlot;

// Compact book record
typedef struct {
    uint32_t isbn_offset;
    uint32_t author_offset;
    uint32_t title_offset;
    uint32_t publisher_offset;
    uint32_t place_offset;
    uint16_t year;
} CompactRecord;

#pragma pack(pop)


// --------- GLOBAL DATA ----------
static const char* g_data    = NULL;
static size_t        g_size    = 0;
static FileHeader* g_header  = NULL;
static HSlot* g_htab    = NULL;
static CompactRecord* g_records = NULL;
static const char* g_strings = NULL;
static size_t        g_hcap    = 0;


// --------- GRACEFUL SHUTDOWN HANDLER (for PGO) ----------
static void handle_shutdown_signal(int signum) {
    const char msg[] = "\nShutdown signal received, exiting gracefully...\n";
    // Explicitly ignore return value
    (void)write(STDERR_FILENO, msg, sizeof(msg) - 1);
    exit(0);
}


// --------- UTILITY: die() ----------
static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

// --------- FNV-1a HASH ----------
static inline uint64_t fnv1a64(const char *s, size_t n) {
    const uint64_t FNV_OFFSET = 1469598103934665603ULL;
    const uint64_t FNV_PRIME  = 1099511628211ULL;
    uint64_t h = FNV_OFFSET;
    for (size_t i = 0; i < n; ++i) {
        h ^= (unsigned char)s[i];
        h *= FNV_PRIME;
    }
    return h;
}

// --------- ISBN NORMALIZATION ----------
static inline size_t normalize_isbn(char *dst, const char *src, size_t len) {
    char *d = dst;
    const char *end = src + len;
    while (src < end) {
        unsigned char c = (unsigned char)*src++;
        if (c == 'x' || c == 'X') *d++ = 'X';
        else if (c >= '0' && c <= '9') *d++ = (char)c;
        if ((size_t)(d - dst) >= 20) break;
    }
    return (size_t)(d - dst);
}

// --------- JSON ESCAPE ----------
static inline size_t json_escape(char *dst, const char *src, size_t len) {
    char *d = dst;
    const char *s = src;
    const char *end = src + len;
    while (s < end) {
        unsigned char c = (unsigned char)*s++;
        switch (c) {
            case '\"': *d++='\\'; *d++='\"'; break;
            case '\\': *d++='\\'; *d++='\\'; break;
            case '\b': *d++='\\'; *d++='b';  break;
            case '\f': *d++='\\'; *d++='f';  break;
            case '\n': *d++='\\'; *d++='n';  break;
            case '\r': *d++='\\'; *d++='r';  break;
            case '\t': *d++='\\'; *d++='t';  break;
            default:
                if (c < 0x20) {
                    static const char hex[] = "0123456789abcdef";
                    *d++='\\'; *d++='u'; *d++='0'; *d++='0';
                    *d++=hex[(c>>4)&0xF]; *d++=hex[c&0xF];
                } else {
                    *d++ = (char)c;
                }
        }
    }
    return (size_t)(d - dst);
}


// --------- LOAD CATALOG FILE ----------
static void load_catalog_file(const char *filename) {
    int fd = open(filename, O_RDONLY);
    if (fd < 0) die("open(%s) failed: %s", filename, strerror(errno));
    
    struct stat st;
    if (fstat(fd, &st) != 0) die("fstat failed: %s", strerror(errno));
    
    // *** KORREKTUR HIER ***
    if (st.st_size < sizeof(FileHeader)) die("Datei zu klein oder ungültig.");
    g_size = (size_t)st.st_size;

    g_data = (const char*)mmap(NULL, g_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (g_data == MAP_FAILED) die("mmap failed: %s", strerror(errno));

    g_header = (FileHeader*)g_data;
    if (strncmp(g_header->magic, "ISBNv1.0", 8) != 0) die("Ungültiges Magic-Word in der Datei.");
    if (g_header->file_size != g_size) die("Dateigröße im Header stimmt nicht mit der Realität überein.");

    g_hcap    = g_header->htab_capacity;
    g_htab    = (HSlot*)(g_data + g_header->htab_offset);
    g_records = (CompactRecord*)(g_data + g_header->records_offset);
    g_strings = (const char*)(g_data + g_header->strings_offset);
    
    madvise((void*)g_data, g_size, MADV_WILLNEED);
    madvise((void*)g_data, g_size, MADV_RANDOM);
}


// --------- FIND SLOT ----------
static inline const HSlot* find_slot(const char *isbn_norm, size_t nlen) {
    if (nlen == 0) return NULL;
    uint64_t h = fnv1a64(isbn_norm, nlen);
    size_t mask = g_hcap - 1;
    size_t idx = (size_t)(h & mask);
    while (1) {
        uint16_t slen = g_htab[idx].isbn_len;
        if (slen == 0) return NULL;
        if (slen == nlen) {
            uint64_t record_idx = g_htab[idx].offset;
            const CompactRecord* record = &g_records[record_idx];
            const char *isbn_from_file = g_strings + record->isbn_offset;
            if (memcmp(isbn_from_file, isbn_norm, nlen) == 0) {
                return &g_htab[idx];
            }
        }
        idx = (idx + 1) & mask;
    }
}


// --------- BUILD JSON ----------
static size_t build_json_for_slot(char *dst, size_t dst_cap, const HSlot *slot) {
    uint64_t record_idx = slot->offset;
    const CompactRecord* rec = &g_records[record_idx];

    const char *s_isbn      = g_strings + rec->isbn_offset;
    const char *s_author    = g_strings + rec->author_offset;
    const char *s_title     = g_strings + rec->title_offset;
    const char *s_publisher = g_strings + rec->publisher_offset;
    const char *s_place     = g_strings + rec->place_offset;

    char *d = dst;
    char *end = dst + dst_cap;

    #define APPEND_JSON_STR_FIELD(key, val_ptr) do { \
        size_t klen = strlen(key); \
        size_t vlen = strlen(val_ptr); \
        if (d + klen + vlen * 2 + 16 > end) return 0; \
        memcpy(d, key, klen); d += klen; \
        d += json_escape(d, val_ptr, vlen); \
        *d++ = '"'; \
    } while(0)

    APPEND_JSON_STR_FIELD("{\"isbn\":\"", s_isbn);
    APPEND_JSON_STR_FIELD(",\"author\":\"", s_author);
    APPEND_JSON_STR_FIELD(",\"title\":\"", s_title);
    
    int year_len = snprintf(d, (size_t)(end-d), ",\"year\":\"%u\"", rec->year);
    if(year_len < 0) return 0;
    d += year_len;

    APPEND_JSON_STR_FIELD(",\"publisher\":\"", s_publisher);
    APPEND_JSON_STR_FIELD(",\"place\":\"", s_place);

    if (d + 1 > end) return 0;
    *d++ = '}';
    
    #undef APPEND_JSON_STR_FIELD
    
    return (size_t)(d - dst);
}

// --------- HTTP SEND ----------
static void http_send(int fd, int status, const char *ctype, const char *body, size_t blen) {
    char hdr[256];
    int hlen = snprintf(hdr, sizeof(hdr), "HTTP/1.1 %d \r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", status, ctype, blen);
    struct iovec iov[2] = {
        { .iov_base = hdr, .iov_len = (size_t)hlen },
        { .iov_base = (void*)body, .iov_len = blen }
    };
    (void)writev(fd, iov, 2);
}

// --------- HANDLE CLIENT ----------
static void handle_client(int cfd) {
    int one = 1;
    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    char req[1024];
    ssize_t n = recv(cfd, req, sizeof(req)-1, 0);
    if (n <= 0) { close(cfd); return; }
    req[n] = '\0';

    char *p = req;
    if (strncmp(p, "GET ", 4) != 0) { close(cfd); return; }
    char *path = p + 4;
    char *sp2 = strchr(path, ' ');
    if (!sp2) { close(cfd); return; }
    *sp2 = '\0';
    
    if (path[0] == '/' && path[1] == '\0') {
        static const char ok[] = "{\"status\":\"ok\"}";
        http_send(cfd, 200, "application/json", ok, sizeof(ok)-1);
        close(cfd); return;
    }
    if (path[0] == '/') path++;

    size_t plen = strcspn(path, "?#");
    char isbn[32];
    size_t ilen = normalize_isbn(isbn, path, plen);
    
    const HSlot *slot = find_slot(isbn, ilen);
    
    char body[16384];
    if (!slot) {
        int bl = snprintf(body, sizeof(body), "{\"error\":\"not found\",\"isbn\":\"%s\"}", isbn);
        http_send(cfd, 404, "application/json", body, (size_t)(bl > 0 ? bl : 0));
        close(cfd); return;
    }

    size_t blen = build_json_for_slot(body, sizeof(body), slot);
    if (blen == 0) {
        static const char err[] = "{\"error\":\"build json failed\"}";
        http_send(cfd, 500, "application/json", err, sizeof(err)-1);
    } else {
        http_send(cfd, 200, "application/json", body, blen);
    }
    close(cfd);
}

// --------- MAKE SERVER SOCKET ----------
static int make_server_socket(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) die("socket failed: %s", strerror(errno));
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) die("bind failed: %s", strerror(errno));
    if (listen(fd, 1024) != 0) die("listen failed: %s", strerror(errno));
    return fd;
}

// --------- MAIN ----------
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <catalog.bin> [port]\n", argv[0]);
        return 1;
    }
    uint16_t port = 8080;
    if (argc >= 3) port = (uint16_t)strtol(argv[2], NULL, 10);

    signal(SIGPIPE, SIG_IGN);
    
    // Register handlers for graceful shutdown (for PGO)
    signal(SIGINT, handle_shutdown_signal);  // For Ctrl+C
    signal(SIGTERM, handle_shutdown_signal); // For 'kill'

    fprintf(stderr, "Lade Katalog-Datei: %s\n", argv[1]);
    load_catalog_file(argv[1]);
    fprintf(stderr, "Katalog geladen: %llu Einträge, Hashtab-Kapazität=%zu, Dateigröße=%.2f MB\n",
        (unsigned long long)g_header->record_count, g_hcap, (double)g_size/1024.0/1024.0);
    
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        rl.rlim_cur = rl.rlim_max;
        setrlimit(RLIMIT_NOFILE, &rl);
    }

    long workers = sysconf(_SC_NPROCESSORS_ONLN);
    if (workers < 1) workers = 1;
    fprintf(stderr, "Starte %ld Worker auf Port %u...\n", workers, (unsigned)port);
    
    for (long i = 0; i < workers; ++i) {
        if (i < workers - 1 && fork() == 0) {
             break;
        } else if (i == workers - 1 && fork() != 0) {
            for (;;) pause();
        }
    }
    
    int sfd = make_server_socket(port);
    for (;;) {
        int cfd = accept4(sfd, NULL, NULL, SOCK_CLOEXEC);
        if (cfd >= 0) {
            handle_client(cfd);
        }
    }

    return 0;
}
