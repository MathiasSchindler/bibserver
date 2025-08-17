# ISBN Server

A high-performance HTTP server for bibliographic data lookup by ISBN, optimized for speed and memory efficiency.

## Overview

This project provides a complete solution for serving bibliographic data from the German National Library (DNB) via a fast HTTP API. It consists of four main components:

- **`isbnserver3`** - High-performance HTTP server with JSON API
- **`build`** - Catalog builder that converts text data to optimized binary format
- **`analyze`** - Data analysis tool for compression estimation
- **`load_tester`** - Load testing utility with detailed performance metrics

## Features

- **Ultra-fast lookups**: Hash table-based ISBN lookup with FNV-1a hashing
- **Memory efficient**: String deduplication reduces memory usage by ~70%
- **High concurrency**: Multi-process architecture utilizing all CPU cores
- **Compact storage**: Binary format with optimized data structures
- **Performance optimized**: Supports PGO (Profile-Guided Optimization) and static linking
- **Simple API**: RESTful JSON interface
- **Embedded-friendly**: Runs efficiently even on Raspberry Pi with 512MB RAM

## Data Source

The bibliographic data comes from the German National Library (DNB) and is available under CC0 license from [https://data.dnb.de/opendata/](https://data.dnb.de/opendata/).

## Requirements

- GCC compiler (GCC-15 recommended for best performance)
- Linux system (tested on AMD Ryzen 9 7900 and Raspberry Pi 2 W)
- Optional: musl-libc for static builds
- Optional: UPX for binary compression

## Building

### Basic Build
```bash
gcc -O3 -march=native -mtune=native isbnserver3.c -o isbnserver3
gcc -O3 build.c -o build
gcc -O3 analyze.c -o analyze
gcc -O3 load_tester.c -o load_tester -lpthread
```

### High-Performance Build with PGO
For maximum performance, use Profile-Guided Optimization:

```bash
# 1. Build instrumented version
gcc-15 -static -specs=/usr/lib/x86_64-linux-musl/musl-gcc.specs \
  -O3 -march=native -mtune=native -flto \
  -fprofile-generate -fprofile-dir=./profdata \
  isbnserver3.c -o isbnserver3-instrumented

# 2. Run typical workload to collect profile data
./isbnserver3-instrumented catalog.bin &
./load_tester localhost 8080 64 100000 isbns.txt
killall isbnserver3-instrumented

# 3. Build optimized version
gcc-15 -static -specs=/usr/lib/x86_64-linux-musl/musl-gcc.specs \
  -O3 -march=native -mtune=native -flto --param=lto-partitions=1 \
  -fprofile-use -fprofile-dir=./profdata \
  -fomit-frame-pointer -fno-stack-protector -funroll-loops \
  -falign-functions=32 -falign-jumps=32 -falign-loops=32 \
  -freorder-blocks-and-partition -Wl,--gc-sections -Wl,--sort-common \
  isbnserver3.c -o isbnserver3-pgo -s

# 4. Optional: Compress with UPX
upx -9 -o isbnserver3-upx isbnserver3-pgo
```

## Usage

### 1. Analyze Your Data
First, analyze your text file to estimate compression ratios:

```bash
./analyze data.txt
```

### 2. Build Binary Catalog
Convert text data to optimized binary format:

```bash
./build data.txt catalog.bin
```

### 3. Start the Server
```bash
./isbnserver3 catalog.bin [port]
```

Example:
```bash
./isbnserver3 catalog.bin 8080
```

### 4. Query the API
```bash
curl localhost:8080/9783848784936
```

Response:
```json
{
  "isbn": "9783848784936",
  "author": "Winkler, Daniela", 
  "title": "European Energy Law",
  "year": "2025",
  "publisher": "C.H.Beck",
  "place": "München"
}
```

### 5. Load Testing
```bash
./load_tester localhost 8080 512 1000000 isbns.txt
```

## Data Format

The input text file should contain pipe-separated values in this format:
```
ISBN|Author|Title|Year|Publisher|Place|DNB_Identifier
```

Example:
```
9783848746811||Evidence in International Criminal Procedure|2040|C.H.Beck|München|1154503968
9783848746842|Rosenthal, Michael|European Merger Control|2040|C.H.Beck|München|1154504506
9783848747184|O'Neill, Aidan|After Brexit: Future Trade Relations|2030|C.H.Beck|München|115450431X
```

## Performance Characteristics

### Desktop Performance (AMD Ryzen 9 7900)
- **Throughput**: ~156,000 requests/second with 512 concurrent connections
- **Memory**: ~950 MB for 12.6 million bibliographic records
- **Latency**: Most requests under 5ms, with 23.3% in 1-2ms range
- **Binary size**: 18KB (basic) to 58KB (PGO) before UPX compression

### Raspberry Pi 2 W Performance

Remarkably, this server runs efficiently even on extremely resource-constrained hardware:

**Hardware Specs:**
- ARM Cortex-A53 (900MHz quad-core)
- 512 MB RAM
- SD Card storage
- WiFi-only connectivity (no Ethernet)

**Performance Results with 12.6 million records (1.3GB text / 950MB binary):**
- **Throughput**: 245 req/s (4 concurrent) to 480 req/s (64 concurrent)
- **Latency**: 5-10ms median with low concurrency
- **Memory Usage**: ~176MB total (44MB per worker process)
- **Binary Size**: 17KB (unoptimized)
- **Stability**: 100,000+ requests without a single error

This exceptional performance on a $10 single-board computer with only 512MB RAM demonstrates the efficiency of the design. The combination of memory-mapped I/O, hash-table lookups, and string deduplication allows serving a database 2.5x larger than available RAM at speeds that rival many modern cloud-based solutions requiring 10-20x more resources.

### Load Test Results (Desktop)
```
✔️  Found:         691,067 records
❓ Not found:    308,933 (valid API responses)
❌ Failed:        0 (connection errors)
⏱️  Duration:       6.39 seconds  
🚀 Throughput:     156,374 requests/second
```

### Latency Distribution (Desktop)
- < 100 µs: 2.6%
- 100-250 µs: 6.6% 
- 250-500 µs: 10.6%
- 500-1000 µs: 17.7%
- 1-2 ms: 23.3%
- 2-5 ms: 25.4%
- 5-10 ms: 8.6%
- 10-25 ms: 4.2%
- 25-50 ms: 0.9%
- \> 50 ms: 0.1%

## API Endpoints

### `GET /{isbn}`
Returns bibliographic data for the given ISBN.

**Success Response (200):**
```json
{
  "isbn": "9783848784936",
  "author": "Author Name",
  "title": "Book Title", 
  "year": "2025",
  "publisher": "Publisher Name",
  "place": "City"
}
```

**Not Found Response (404):**
```json
{
  "error": "not found",
  "isbn": "9783848784936"
}
```

### `GET /`
Health check endpoint.

**Response (200):**
```json
{
  "status": "ok"
}
```

## Architecture

- **Hash Table**: FNV-1a hash function with linear probing
- **String Deduplication**: Shared string storage to minimize memory usage  
- **Multi-Process**: Forks worker processes equal to CPU core count
- **Memory Mapping**: Uses mmap for efficient file access
- **Zero-Copy**: Minimal data copying in hot paths

## Binary File Format

```
FileHeader {
  magic[8]          // "ISBNv1.0"
  file_size         // Total file size
  htab_capacity     // Hash table capacity  
  record_count      // Number of records
  htab_offset       // Hash table offset
  records_offset    // Records array offset
  strings_offset    // String blob offset
}
```

## Limitations

⚠️ **This is not production-ready software!**

- No input validation or sanitization
- No rate limiting or DoS protection
- No authentication or authorization
- No HTTPS support
- Optimized purely for speed, not security

## License

This project is released under CC0 (Public Domain). The bibliographic data is also under CC0 from the German National Library.

## Performance Tips

1. Use PGO compilation for 10-15% performance improvement
2. Run on systems with fast RAM and multiple CPU cores
3. Use musl-libc for smaller, faster static binaries
4. Consider NUMA topology for very large datasets
5. UPX compression reduces binary size without runtime overhead
6. For Raspberry Pi: Consider reducing workers to 2 for better memory/performance balance

## Contributing

This project was largely generated by an LLM and optimized for a specific use case. Feel free to fork and adapt for your needs.
