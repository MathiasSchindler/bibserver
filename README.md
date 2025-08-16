High-Performance ISBN Server
This project provides a high-performance, read-only web service for querying bibliographic data by ISBN. It is designed for maximum speed and efficiency, capable of handling hundreds of thousands of requests per second on modern hardware. The server uses a custom, memory-mapped binary file format to achieve its performance.

The data is sourced from the Deutsche Nationalbibliothek (DNB) Open Data and is available under the CC0 1.0 Universal license.

This project was created as a proof-of-concept, largely with the assistance of an LLM, to explore high-performance computing in C. It is not intended for production use as it lacks security features to handle malicious requests.

Features ✨
High Performance: Serves over 150,000 requests per second on a standard desktop computer.

Efficient Memory Usage: Employs a custom binary format with string deduplication to significantly reduce the data's memory footprint.

Multi-Worker Architecture: Forks into multiple processes to take full advantage of multi-core CPUs.

Simple API: Provides a clean, straightforward JSON API for ISBN lookups.

Comprehensive Toolset: Includes tools for data analysis, binary catalog construction, and load testing.

Components
The project consists of four main C programs:

isbnserver3.c: The core of the project. It's a multi-process, high-performance HTTP server that listens for GET requests containing an ISBN (e.g., /9783848784936) and returns the corresponding bibliographic data as a JSON object.

build.c: A utility that converts a raw, pipe-separated text file (.txt) into the custom, optimized binary format (catalog.bin) used by the server. This process involves analyzing all strings, deduplicating them to save space, and building a highly efficient hash table for quick lookups.

analyze.c: A helper tool to parse the raw text data file and provide an estimate of how much space can be saved through string deduplication. This is useful for understanding the data's characteristics before building the final catalog file.

load_tester.c: A powerful, multi-threaded load testing client designed to benchmark the server's performance. It sends a massive number of requests and provides detailed statistics, including requests per second and a latency histogram.

Getting Started
Follow these steps to get the server up and running.

1. Prerequisites
You will need a C compiler like gcc and a standard C library (glibc or musl).

2. Prepare the Data
First, obtain the bibliographic data from the DNB Open Data portal. You need to format this data into a simple pipe-separated value (|) text file. The expected format is:

ISBN|Author|Title|Year|Publisher|Place|DNB-Identifier
Example (data.txt):

9783848746811||Evidence in International Criminal Procedure|2040|C.H.Beck|München|1154503968
9783848746842|Rosenthal, Michael|European Merger Control|2040|C.H.Beck|München|1154504506
9783848747184|O'Neill, Aidan|After Brexit: Future Trade Relations Between the UK and the European Union|2030|C.H.Beck|München|115450431X
3. Analyze the Data (Optional)
Before building the catalog, you can analyze your text file to see the potential for data size reduction.

Bash

# Compile the analyzer
gcc analyze.c -o analyze

# Run the analysis
./analyze data.txt
4. Build the Binary Catalog
Now, convert your .txt file into the catalog.bin format. This may take some time and consume a significant amount of RAM depending on the size of your input file.

Bash

# Compile the build tool
gcc build.c -o build

# Run the build process
./build data.txt catalog.bin
5. Run the Server
With the catalog.bin file ready, you can compile and start the web server.

Bash

# Compile the server
gcc isbnserver3.c -o isbnserver3

# Start the server on the default port 8080
./isbnserver3 catalog.bin

# Or specify a different port
./isbnserver3 catalog.bin 8081
The server will load the catalog into memory and start listening for requests.

6. Query the Server
You can now query the server using curl or any other HTTP client.

Bash

curl localhost:8080/9783848784936
Example Response:

JSON

{"isbn":"9783848784936","author":"Winkler, Daniela","title":"European Energy Law","year":"2025","publisher":"C.H.Beck","place":"München"}
A request to the root path / will return a simple status message:

Bash

curl localhost:8080/
Response:

JSON

{"status":"ok"}
Performance 🚀
The server is optimized for extreme read performance. The following results were achieved on a desktop computer with an AMD Ryzen 9 7900 CPU running Linux.

Load Test Execution
To run a load test, you need a file containing a list of ISBNs to query (e.g., isbns.txt).

Bash

# Compile the load tester
gcc load_tester.c -o load_tester -pthread

# Run a test with 512 concurrent threads and 1,000,000 total requests
./load_tester localhost 8080 512 1000000 isbns.txt
Benchmark Results
==========================================
               TEST-ERGEBNIS
==========================================
 ✔️  Gefunden:         691067
 ❓ Nicht gefunden:    308933 (API-Erfolg)
 ❌ Fehlgeschlagen:    0 (Verbindungsfehler o.ä.)
 ⏱️  Gesamtdauer:       6.39 Sekunden
 🚀 Durchsatz:         156374.01 Anfragen/Sekunde
==========================================

--- Latenz-Histogramm (alle erfolgreichen Anfragen) ---
 < 100 µs    |    25785 (  2.6%) | ####
 100-250 µs  |    66149 (  6.6%) | ##########
 250-500 µs  |   105647 ( 10.6%) | ################
 500-1000 µs |   176997 ( 17.7%) | ###########################
 1-2 ms      |   233045 ( 23.3%) | ####################################
 2-5 ms      |   254003 ( 25.4%) | ########################################
 5-10 ms     |    85585 (  8.6%) | #############
 10-25 ms    |    42469 (  4.2%) | ######
 25-50 ms    |     8994 (  0.9%) | #
 > 50 ms     |     1326 (  0.1%) |
Advanced Compilation (for Maximum Performance)
For the best possible performance, the server can be compiled using advanced techniques like Profile-Guided Optimization (PGO) and a static link against musl-libc.

1. Instrumentation
First, compile an instrumented binary that will generate profile data.

Bash

# Create a directory for profile data
mkdir profdata

# Compile the instrumented server
gcc-15 -static -specs=/usr/lib/x86_64-linux-musl/musl-gcc.specs \
    -O3 -march=native -fprofile-generate -fprofile-dir=$(pwd)/profdata \
    isbnserver3.c -o isbnserver3-instrumented
2. Profile Generation
Run the instrumented server and generate realistic workload data using the load tester. This will create .gcda files in the profdata directory.

Bash

# Run the instrumented server
./isbnserver3-instrumented catalog.bin

# In another terminal, run the load tester
./load_tester localhost 8080 24 5000000 isbns.txt
3. Final PGO Build
Now, compile the final binary using the generated profile data.

Bash

gcc-15 -static -specs=/usr/lib/x86_64-linux-musl/musl-gcc.specs \
    -O3 -march=native -mtune=native \
    -flto --param=lto-partitions=1 \
    -fprofile-use -fprofile-dir=$(pwd)/profdata \
    -fomit-frame-pointer -fno-stack-protector -funroll-loops \
    -falign-functions=32 -falign-jumps=32 -falign-loops=32 \
    -freorder-blocks-and-partition \
    -Wl,--gc-sections -Wl,--sort-common \
    isbnserver3.c -o isbnserver3-final-pgo -s
4. (Optional) Compress with UPX
For a smaller binary size, you can compress the final executable with UPX.

Bash

upx -9 -o ./isbnserver3-upx ./isbnserver3-final-pgo
Binary Size Comparison
The different compilation methods result in vastly different binary sizes:

File Name	Size	Description
isbnserver3	18.6 kB	Standard gcc build
isbnserver3-glibc-instrumented	52.0 kB	Instrumented for PGO (glibc)
isbnserver3-final-pgo	58.8 kB	PGO-optimized with musl-libc (static)
isbnserver3-upx	30.0 kB	PGO build compressed with UPX

Export to Sheets
⚠️ Disclaimer
This project is a performance benchmark and a technical demonstration. It is not suitable for production environments. It lacks essential security features, such as input sanitization and protection against denial-of-service attacks. Use it at your own risk.

License
This project is released into the public domain under the CC0 1.0 Universal license. You are free to use, modify, and distribute the code for any purpose without restriction.
