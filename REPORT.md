# Distributed Mutex Locks, Distributed Shared Memory, Map-Reduce, and K-Means

Implementation report for Part 1 (distributed mutex locks), Part 2 (distributed shared memory), Part 3 (distributed Map-Reduce and Word Count), and Part 4 (distributed K-Means). All components are written in C++17 on top of gRPC.

---

## 1. Overview

| Component | Files | gRPC port | RPC log file (one per node) |
|---|---|---|---|
| Distributed mutex locks | `psu_lock.cc`, `psu_lock.h`, `psu_lock.proto` | 50051 | `lock-rpc-log-file<id>.txt` |
| Distributed shared memory (DSM) | `psu_dsm_system.cc`, `psu_dsm_system.h`, `psu_dsm.proto` | 50053 | `dsm-rpc-log-file<id>.txt` |
| Distributed Map-Reduce & Word Count | `psu_mr.cc`, `psu_mr.h`, `app2.cc` | Uses 50051 & 50053 | Uses lock & DSM logs |
| Distributed K-Means on Map-Reduce | `psu_kmeans.cc`, `psu_kmeans.h` | Uses 50051 & 50053 | Uses lock & DSM logs |

Setup shared across all components:

- `node_list.txt` lists the machines. Every line except the last is a client/worker node (`0 .. dir_id - 1`). The last line (`dir_id = nodes.size() - 1`) is the directory server.
- Each process determines its own `node_id` (and `worker_id`) as the index of its hostname in `node_list.txt`.
- Every node creates gRPC client stubs to its peers and starts its own gRPC server.
- All outbound RPCs enable `set_wait_for_ready(true)` so that nodes started manually at slightly different times wait for peers' gRPC servers to come online rather than failing immediately.
- Every RPC is logged by the caller immediately before invoking the stub in the format:
  `----RPC call from <sender> to <receiver> for <function> with arguments <%d or %p> ----`
  Lock calls print the lock number, while DSM calls print the page-aligned address or page ID (or the requested byte size for `Alloc`).

---

## 2. Distributed Mutex Locks (Ricart–Agrawala)

### 2.1 Algorithm

We followed the Ricart–Agrawala mutual exclusion algorithm directly:

| Algorithm Concept | Implementation |
|---|---|
| `Enter_mutex()` | `psu_mutex_lock()` |
| `Exit_mutex()` | `psu_mutex_unlock()` |
| `Recv_req(k, j)` | `LockServiceImpl::RecvRequest()` |
| `send(REPLY, i)` | `send_reply()`, received by `LockServiceImpl::RecvReply()` |
| `send(REQUEST, ...)` | `send_request()` |
| `myseqno`, `highestseqno`, `requesting_cs` | Fields of `struct Lock` (one record per lock ID) |
| Deferred replies | `deferred[]` boolean array inside `struct Lock` |

Each lock number has its own `Lock` record (`locks[]`, up to `MAX_LOCKS`). Alongside sequence numbers and `requesting_cs`, each record stores a local `std::mutex`, a `std::condition_variable`, a `replies` counter, and a `deferred[]` array tracking which peers are owed a reply upon exit.

### 2.2 How It Works

**Acquiring the lock (`psu_mutex_lock`).**
1. Set `requesting_cs = true`, choose `myseqno = highestseqno + 1`, and reset `replies = 0`.
2. Send `RecvRequest` RPCs to all $n - 1$ peer client nodes.
3. Sleep on the condition variable until `replies == n - 1`. Each incoming `RecvReply` increments `replies` and notifies the waiting thread.

**Receiving a request (`RecvRequest`).** The handler updates `highestseqno = max(highestseqno, k)` and evaluates the Ricart–Agrawala priority condition:

```cpp
defer = L.requesting_cs && (k > L.myseqno || (k == L.myseqno && j > my_id));
```

If `defer` is `true`, the handler sets `deferred[j] = true` and holds the reply; otherwise, it immediately sends `RecvReply` back to node `j`.

**Releasing the lock (`psu_mutex_unlock`).** Set `requesting_cs = false`, snapshot and clear `deferred[]`, and send `RecvReply` to every deferred node.

**Tie-breaking example.** Suppose Node 0 and Node 1 concurrently request the same lock with sequence number 1:
- Node 0 receives Node 1's request (`k = 1, j = 1`). Because `k == myseqno` and `1 > 0`, Node 0 defers.
- Node 1 receives Node 0's request (`k = 1, j = 0`). Because `0 > 1` is false, Node 1 replies immediately.
- Node 0 collects all replies and enters the critical section; once Node 0 unlocks, it sends its deferred reply to Node 1.


---

## 3. Distributed Shared Memory (DSM)

### 3.1 Architecture & gRPC Protocol

The same binary is deployed on every machine. In `psu_dsm_init()`, the node whose ID equals `dir_id` (the last entry in `node_list.txt`) starts `DirectoryImpl` on port `50053` and blocks indefinitely in `dir_server->Wait()`. All other nodes (`0 .. dir_id - 1`) start `NodeImpl` on port `50053` in the background, map the shared heap, install the `SIGSEGV` handler, and run the application.

```
   Client Node (0 .. dir_id-1)                 Directory Node (dir_id)
   ---------------------------                 -----------------------
   Application Thread                          pages: map<int64_t, Page>
   SIGSEGV fault_handler()  --- Directory ---> names: map<string, uint64_t>
   NodeImpl gRPC Server     <---- Node ------- DirectoryImpl gRPC Server
```


### 3.2 Hardware-Assisted Fault Interception (`mprotect` + `SIGSEGV`)

The application executes ordinary C/C++ memory loads and stores without manual read/write barriers. Coherence is enforced using virtual memory page permissions (`PAGE_SIZE = 4096`):

1. **State to OS permission mapping:**
   - `INVALID` $\rightarrow$ `PROT_NONE`
   - `RO` (Read-Only) $\rightarrow$ `PROT_READ`
   - `RW` (Read-Write) $\rightarrow$ `PROT_READ | PROT_WRITE`
2. **Fault trapping:** Whenever a thread reads from a `PROT_NONE` page or writes to a `PROT_NONE` / `PROT_READ` page, the CPU raises a page fault and the Linux kernel invokes `fault_handler()` on the faulting thread before the memory instruction completes.
3. **Fault handling & recovery:** `fault_handler()` communicates with the directory, copies any required 4 KB page payload into local memory, updates page permissions via `mprotect()`, releases the directory's page lock, and returns—causing the CPU to transparently retry and complete the faulting instruction.

### 3.3 0-Based Page ID Mapping for both Heap and Data Segments

Because ASLR and differing binary layouts can place both the heap and global variables at different virtual addresses on each machine, nodes never exchange raw pointers. Instead, every shared page is identified by a compact, node-independent `int64_t` page ID:

- **Shared Heap (`id` in `0 .. HEAP_PAGES - 1`, where `HEAP_PAGES = 512`):**
  - During `psu_dsm_init()`, each client reserves `HEAP_SIZE = 512 * 4096` bytes (`2 MB`) using `mmap(nullptr, HEAP_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)` and records the returned base pointer in `heap_base`.
  - When `psu_dsm_malloc(name, size)` is called, the client sends `Alloc(name, size)` to the directory. Under `dir_table_m`, the directory rounds `size` up to a multiple of `PAGE_SIZE` (`(size + 4095) / 4096 * 4096`), assigns `heap_next` on first sight of `name`, and returns that byte offset.
  - The client returns `(psu_dsm_ptr_t)(heap_base + reply.addr())`. Any address inside `[heap_base, heap_base + HEAP_SIZE)` maps directly to page ID `(addr - heap_base) / PAGE_SIZE`.
- **Data Segments (`id >= HEAP_PAGES`, starting at `512`):**
  - When `psu_dsm_register_datasegment(psu_ds_start, psu_ds_size)` is called, the node computes `npages = psu_ds_size / PAGE_SIZE` and assigns sequential IDs starting at `first_page = HEAP_PAGES + page_addrs.size()`.
  - Each page's local virtual address (`psu_ds_start + i * PAGE_SIZE`) is pushed into `page_addrs`.
  - `page_addr(id)` performs an $O(1)$ lookup (`heap_base + id * PAGE_SIZE` for `id < 512`, or `page_addrs.at(id - 512)` for `id >= 512`), while `page_id(addr)` translates a local page-aligned address back to its global ID.


### 3.4 Directory Metadata and Per-Page Serialization

On the directory node, `pages` is a `std::map<int64_t, Page>` protected during lookup/insertion by `dir_table_m` (via `get_page(id)`):

```cpp
struct Page {
    mutex m;
    condition_variable cv;
    vector<int> state = vector<int>(nodes.size(), INVALID);
    bool busy = false;
};
```

- **Why `std::map<int64_t, Page>`:** Heap pages are created lazily on first access rather than upfront during `Alloc`. A node-based map supports sparse insertion and guarantees **reference stability** (`Page&`) even as new pages are added concurrently.
- **Per-page lock (`busy` + `m` + `cv`):** Each `Page` row has its own synchronization state so faults on different pages proceed in parallel without blocking one another. `lock_and_get_page(id)` waits until `!p.busy` and sets `p.busy = true`. Because the lock must remain held across a network round-trip (while the requester installs the page) and be unlocked by a separate `ReleaseLock` RPC on a different gRPC worker thread, a boolean `busy` flag paired with a condition variable is used rather than holding a `std::mutex` across RPCs.

### 3.5 MSI Coherence Protocol Flows

#### Read Miss (`ReadRequest`)
```
   P1 (Requester)            Directory                 P2 (Holder)
        |  ReadRequest(page)    |                          |
        |---------------------->|  lock_and_get_page()     |
        |                       |  ForwardRead(page)       |
        |                       |------------------------->| 
                                                    mprotect (READ)             
        |                       |                          | 
                                        reply->set_data(addr, 4096)
        |                       |<-------------------------|
        |<----------------------|  update P2->RO, P1->RO   |
        |  install & PROT_READ  |                          |
        |  ReleaseLock(page)    |                          |
        |---------------------->|  busy = false, notify()  |
```
1. The directory locks the page row and scans `0 .. dir_id - 1` for an existing `holder` (`p.state[i] != INVALID`).
2. It invokes `ForwardRead` on `holder`, passing `ReadRequest`'s own `PageReply* reply` directly into the stub call.
3. On `holder`, `NodeImpl::ForwardRead` first downgrades the page to `PROT_READ` (preventing concurrent local writes during the copy) and copies the 4,096 bytes into `reply->data()`.
4. The directory updates `p.state[holder] = RO` (if it was `RW`) and `p.state[requester] = RO`, returning `reply` to `P1`.
5. `P1` installs the page, sets `PROT_READ`, and calls `ReleaseLock`.

#### Write Miss (`WriteRequest`)
```
   P1 (Writer)               Directory        Holders (P2, P3, ...)
        |  WriteRequest(page)   |                          |
        |---------------------->|                          |
        |                   lock_and_get_page()            |
        |                    Invalidate                    |
        |                       |------------------------->|
        |                       |                        copy data
        |                       |                          |
        |                       |                  mprotect (NONE)
        |                       |<-------------------------|
        |                set others->INVALID, P1->RW       |
        |<----------------------|                          |
        |  install & PROT_RW    |                          |
        |  ReleaseLock(page)    |                          |
        |---------------------->|  busy = false, notify()  |
```
1. The directory locks the page row and checks whether the writer already holds a read-only copy (`local_copy = (p.state[writer] != INVALID)`).
2. It loops through all other nodes `i != writer` that hold a valid copy (`p.state[i] != INVALID`) and sends `Invalidate(page, send_data)`:
   - If `!local_copy && !got_page_data`, the first holder receives `send_data = true` and `reply` directly, copying its 4,096 bytes into `reply` before calling `mprotect(addr, PAGE_SIZE, PROT_NONE)`.
   - All subsequent holders receive `send_data = false` and `&dummy` (a placeholder `PageReply` so gRPC's internal `reply->Clear()` does not overwrite the data already collected from the first holder).
   - Each invalidated holder is marked `p.state[i] = INVALID`.
3. **Zero-initialized heap pages:** If `!local_copy && !got_page_data` after checking all nodes (meaning this is the very first write to a newly `psu_dsm_malloc`-allocated heap page), the directory populates `reply->set_data(string(PAGE_SIZE, '\0'))`.
4. **Read-to-Write upgrade:** If `local_copy` was `true`, no data is transferred (`reply->data()` remains empty); the directory simply invalidates all other sharers and upgrades `p.state[writer] = RW`.

### 3.6 Fault Handler Execution (`fault_handler`)

1. Aligns the faulting address `info->si_addr` down to its 4 KB page boundary (`(((uintptr_t)info->si_addr) / PAGE_SIZE) * PAGE_SIZE`) and converts it via `page_id()`.
2. Inspects bit 1 of the x86-64 page-fault error code (`context->uc_mcontext.gregs[REG_ERR] & 0x2`) to distinguish writes from reads.
3. Calls `WriteRequest` or `ReadRequest` inside a scoped block (ensuring each gRPC `ClientContext` is destroyed before `ReleaseLock` creates a new one).
4. If `!reply.data().empty()`, temporarily sets `PROT_READ | PROT_WRITE`, copies the 4,096 bytes with `memcpy`, and then applies the final protection (`PROT_READ | PROT_WRITE` for writes, `PROT_READ` for reads).
5. Calls `ReleaseLock` so the directory can unblock the next queued request for that page.

### 3.7 Data Segment Registration (`psu_dsm_register_datasegment`)

Each node registers its global data segment with `RegisterSegment(first_page, npages, node_id)`. Under `dir_table_m`, the directory checks whether `pages.count(request->start()) != 0`:
- **First registrant (`reply.first() == true`):** The directory initializes rows `start .. start + size - 1` with `state[node] = RW`. That node retains its initial global data and read/write permissions.
- **Subsequent registrants (`reply.first() == false`):** The directory leaves ownership unchanged and the client calls `mprotect(psu_ds_start, psu_ds_size, PROT_NONE)`, forcing it to fault and fetch up-to-date pages on demand.

---

## 4. Evolution of the DSM Communication Design

### 4.1 Initial Slide-Literal Design (Peer-to-Peer Transfer)

Our initial prototype implemented the message flow from the lecture slides literally:
1. Requester `P1` sent `ReadRequest` / `WriteRequest` to the directory.
2. The directory sent `ForwardRead` / `Invalidate` to holder `P2` and waited for an `Ack`.
3. `P2` opened a separate outbound RPC (`SendPage`) directly to `P1`'s `Node` service to deliver the 4 KB payload.
4. `P1` received a separate `PageReply` from the directory indicating that the WriteRequest is completed and to send ReleaseLock to unlock the page.

### 4.2 Why We Refactored It

- **Cross-thread handoff complexity:** Because `SendPage` arrived on a gRPC server thread while `fault_handler()` was blocked on a client RPC, `P1` required complex and lengthy logic to pass the 4 KB page safely between threads.
- **Timing hazards:** If the directory replied to `P1` before `P2`'s `SendPage` RPC finished, `fault_handler()` could wake up before the payload arrived.
- **Redundant proto messages:** We had to maintain separate `PageData`, `DataSource`, and `SendPage` definitions alongside `PageReply`.

### 4.3 Final Relay Design

We unified `ForwardRead`, `Invalidate`, `ReadRequest`, and `WriteRequest` around a single `PageReply { bytes data = 1; }` message and routed page payloads directly through the directory's RPC response:

```cpp
// DirectoryImpl::ReadRequest forwards directly into P1's reply object:
node_stubs[holder]->ForwardRead(&ctx, forward_req, reply);
```

Although relaying the 4 KB page through the directory adds one network hop on cold misses, it eliminated an entire RPC endpoint (`SendPage`), removed client-side thread synchronization inside the signal handler, and made every fault a clean request–response cycle.

---

## 5. Distributed Map-Reduce & Word Count (Part 3)

### 5.1 Overall Architecture (`psu_mr.cc`, `psu_mr.h`, `app2.cc`)

To build the distributed Map-Reduce runtime (`psu_mr`), we started from the TA's single-node multi-threaded `app1.cc` reference design and generalized it to run across multiple cluster nodes, where each worker node executes one worker thread (`worker_id` from `0` to `TOTAL_THREADS - 1`) and communicates exclusively through our Part 2 DSM and Part 1 distributed locks.

| Interface / Primitive | Implementation Details |
|---|---|
| `psu_mr_setup(nthreads)` | Reads `node_list.txt` (excluding the trailing directory server entry), validates `TOTAL_THREADS == nodes.size()`, resolves `worker_id` via `gethostname()`, initializes distributed lock `DIST_LOCKNO = 0`, initializes `map_barrier[0] = TOTAL_THREADS` and `red_barrier[0] = TOTAL_THREADS`, and registers both barriers as 4,096-byte page-aligned DSM segments. |
| `task_split(size, &start, &end)` | Deterministically partitions any index range `[0, size)` across workers using `*start = (worker_id * size) / TOTAL_THREADS` and `*end = ((worker_id + 1) * size) / TOTAL_THREADS`, evenly distributing any remainder across workers without gaps. |
| `barrier(volatile int *counter)` | Atomically decrements `*counter` in DSM under `DIST_LOCKNO`, then polls `while (*counter > 0) usleep(10000);` until all participating workers reach the barrier. |
| `psu_mr_map(map_fp, in, out)` | Invokes the user's `map_fp(in, out)` and waits on `barrier(&map_barrier[0])` so all intermediate map outputs are globally visible in DSM before reduction begins. |
| `psu_mr_reduce(reduce_fp, in, out)` | Invokes the user's `reduce_fp(in, out)` and waits on `barrier(&red_barrier[0])` so all reduced partitions are finalized in DSM before output collection. |

### 5.2 Execution Lifecycle & Word Count (`app2.cc`)

Every participating worker node must register its shared segments and complete `setup()` before entering the Map-Reduce phases:

1. **Registration & Setup Phase:**
   - All nodes register the shared page-aligned arrays (`inp_kv`, `out_kv`, `total_words`, `total_unique_words`) via `psu_dsm_register_datasegment()`, invoke `psu_mr_setup(num_workers)`, and initialize application lock `1` (`psu_init_lock(1)`).
   - Each node runs `setup(input_file)` to parse the input text into `inp_kv`, populate a local `std::set<std::string>` of unique tokens (converted into a sorted `std::vector<std::string> unique_words`), and record `total_words` and `total_unique_words`.
2. **Map Phase (`mapper`):**
   - Each worker calls `task_split(total_words, &start, &end)` to claim its disjoint slice of `inp_kv` and emits `(word, 1)` by setting `kv[i].value = 1` (protected under distributed mutex lock `1` during shared page updates).
   - `psu_mr_map` blocks at `map_barrier` until every worker finishes mapping.
3. **Reduce Phase (`reducer`):**
   - Rather than partitioning by raw input index, reducers partition the **intermediate key space** via `task_split(total_unique_words, &start, &end)`.
   - Each reducer iterates over its assigned slice of unique keys (`unique_words[start .. end - 1]`), scans the full `inp_kv` array in DSM to sum all `value` entries matching each key, and writes the final `(key, count)` pair into its corresponding disjoint slot `output[i]` in shared `out_kv` under distributed mutex lock `1`.
   - `psu_mr_reduce` blocks at `red_barrier` until all reducers complete.
4. **Output Collection & Shutdown Synchronization:**
   - Once past `red_barrier`, Worker 0 (`get_worker_id() == 0`) reads the consolidated, already-sorted `out_kv[0 .. total_unique_words - 1]` from DSM and writes `<word> : <count>` lines to the output file.
   - Non-zero workers wait on a sleep timer before exiting so Worker 0 can complete its DSM page reads without peers terminating prematurely.

---

## 6. Distributed K-Means on Map-Reduce (Part 4)

### 6.1 Overall Architecture (`psu_kmeans.cc`)

Using the exact `psu_mr_map()` and `psu_mr_reduce()` abstractions from Part 3, we implemented single-iteration K-Means clustering across distributed nodes:

- **Shared DSM Data Structures:**
  - `Point points[MAX_POINTS] __attribute__((aligned(4096)))`: Stores `(float x, float y, int centroid_id)` for all $n$ data points (`MAX_POINTS = 4096`).
  - `Centroid centroids[512] __attribute__((aligned(4096)))`: Stores `(float x, float y)` for the $c$ cluster centroids (`512 * 8 bytes = 4,096 bytes = 1` exact 4 KB page).
- **Initialization & Registration:**
  - Every participating node registers `&points` and `&centroids` via `psu_dsm_register_datasegment()`, runs `setup(input_file)` to load the $n$ points (`centroid_id = -1`) and $c$ initial centroids, and calls `psu_mr_setup(num_workers)`.
- **Map Phase (`map_kmeans`):**
  - Calls `task_split(num_points, &start, &end)` so each worker processes a disjoint subset of points.
  - For each point `pts[i]`, computes the squared Euclidean distance $dx^2 + dy^2$ to every centroid `centroids[j]`, finds the nearest centroid `j`, and updates `pts[i].centroid_id = j` under distributed mutex lock `1`.
  - `psu_mr_map` synchronizes all workers at `map_barrier` before reduction starts.
- **Reduce Phase (`reduce_kmeans`):**
  - Calls `task_split(num_centroids, &start, &end)` so each worker owns a disjoint subset of centroid IDs (e.g., 1 centroid per worker when $c = 4$ and `num_workers = 4`).
  - For each assigned centroid `i`, scans all `num_points` entries in `pts` (fetching updated pages via DSM), accumulates `sumx`, `sumy`, and `count` for points with `pts[j].centroid_id == i`, computes the new mean coordinates `(sumx / count, sumy / count)` in `double` precision, updates `cts[i]` under lock `1`, and prints the updated centroid.
  - `psu_mr_reduce` synchronizes all workers at `red_barrier`.
- **Final Output & Worker Keep-Alive (`sleep(60)`):**
  - Worker 0 (`get_worker_id() == 0`) reads the updated `centroids[0 .. num_centroids - 1]` from DSM and writes the $c$ final centroid coordinates to `output.txt`.
  - All other worker nodes execute `sleep(60)` before returning from `main()` so their `NodeImpl` gRPC servers remain active while Worker 0 faults in the updated centroid pages.

---

## 7. Challenges Faced and How We Overcame Them

### 7.1 DSM & Lock Layer Challenges

- Mapped invalid pages with `PROT_NONE` and installed a `SIGSEGV` handler (`SA_SIGINFO`) that resolves the fault via gRPC and lets the CPU retry the instruction.
- Inspected `context->uc_mcontext.gregs[REG_ERR] & 0x2` inside `fault_handler()` so a write to a `PROT_NONE` page immediately requests `RW` ownership in one round-trip.
- Used a per-row `bool busy` flag + `std::condition_variable` rather than keeping a `std::mutex` locked across network calls (which would cause undefined behavior when unlocked by a different gRPC worker thread).
- Passed `reply` only to the first holder with `send_data = true` and passed a separate `dummy` `PageReply` to remaining holders (`send_data = false`), preventing gRPC from calling `reply->Clear()` and wiping out the fetched page. 
- Modified the test cases provided to add a `sleep()` timer at the end of the program to keep the nodes alive and respond to incoming RPC calls.


### 7.2 Map-Reduce & K-Means Challenges

- Without `volatile`, the compiler cached `*counter` in a register inside `while (*counter > 0)`, never executing a memory load to trigger a `SIGSEGV` page fault after peers decremented the counter. Declaring `map_barrier` and `red_barrier` as `volatile int` forced every iteration to read from memory.
- **Page-sharing collisions (`"Access to unshared address"`) on small globals** : Registering single 4-byte integers (`map_barrier`, `red_barrier`, `total_words`) caused `mprotect(..., 4096, PROT_NONE)` to lock out unrelated neighboring globals placed on the same 4 KB OS page by the linker. Padding each shared scalar into a 4,096-byte page-aligned buffer (`int[1024] __attribute__((aligned(4096)))`) isolated every DSM variable onto its own dedicated page.
- Even when workers wrote to disjoint indices (`out_kv[start..end-1]` or `points[start..end-1]`), adjacent structs shared the same 4 KB OS page, causing rapid `WriteRequest`/`Invalidate` across nodes. Wrapping shared writes in `psu_mutex_lock(1)` / `psu_mutex_unlock(1)` serialized page ownership cleanly and eliminated lost updates.
- When Workers `1..N-1` exited immediately after `psu_mr_reduce()`, their `NodeImpl` servers shut down before Worker 0 finished reading `out_kv` or `centroids` to write `output.txt`. Because gRPC stubs had `set_wait_for_ready(true)`, Node 0 blocked indefinitely waiting on dead peers' `ForwardRead` endpoints. Adding a `sleep(60)` timer on non-zero workers kept their DSM servers alive until Node 0 completed file I/O.
- We tried to build a barrier that would allow setup on single node and sharing via DSM to other worker nodes as well as using the same barrier to allow Node 0 to write the output while making the other nodes wait. However, this approach gave segmentation faults and errors mentioning "Access to unshared memory" which meant the program was not correctly setting up the DSM for the barrier. As a result in consideration of time, we decided to proceed with initialization and setup on each node.

---

## 8. Limitations and Assumptions

- **All participating nodes must register and run setup before execution:** Every worker node must call `psu_dsm_register_datasegment()` in identical order, complete `setup()`, and initialize `psu_mr_setup()` before entering `psu_mr_map()` and `psu_mr_reduce()`.
- **Nodes must remain alive until Node 0 finishes writing output:** Because any worker may hold the sole `RW` or `RO` copy of reduced output pages, non-zero workers wait via `sleep(60)` before exiting so Node 0 never stalls on `ForwardRead` RPCs while writing `output.txt`.
- **Fixed buffer and shared heap capacities:** `HEAP_PAGES` is fixed at `512` (`2 MB`), `MAX_WORDS` at `40,960`, and `MAX_POINTS` at `4,096`, with all shared segments sized as exact multiples of `4,096` bytes.
- **Single-threaded worker execution per node:** Each cluster worker process runs a single application thread (paired with background gRPC server threads).

---

## 9. Verification & Test Results

### 9.1 Sequential Consistency Test (DSM)
To verify sequential consistency across nodes, two page-aligned globals `a` and `flag` were registered via `psu_dsm_register_datasegment(&a, 4096 * 2)` (pages `512` and `513`):
- **Node 0 (Writer):** Executes `a = 1; flag = 1;`
- **Node 1 (Reader):** Spins on `while (flag == 0);` and prints `printf("a = %d\n", a);`

Node 1 caches page `513` in `RO` state during the spin loop, receives an `Invalidate` when Node 0 writes `flag = 1`, faults to fetch `flag == 1`, and then faults on page `512` to fetch `a == 1`, confirming that Node 1 never observes `flag == 1` with a stale `a == 0`.

### 9.2 Distributed Sorting (DSM)
Used the provided `app1.cc` to stress test our DSM implementation. Verified the correctness of the implementation by writing the output `(cout)` into a text file and verifying the data is in sorted order.

### 9.3 Word Count on Distributed Map-Reduce (`app2.cc`)
- **Test Inputs:** Verified using the provided `input1.txt` (poem corpus, 129 unique tokens) and `input2.txt` (large Shakespeare/Hamlet corpus) across 4 worker nodes plus 1 directory node.
- **Result:** All unique words and their aggregated counts written by Node 0 to `output.txt` matched the reference output files (`output1.txt` and `output2.txt`) identically.

### 9.4 Distributed K-Means on Map-Reduce (`psu_kmeans.cc`)
- **Test Inputs:** Verified using the provided K-Means test datasets ($c = 4$ initial centroids, single iteration) across 4 worker nodes plus 1 directory node.
- **Result:** Node 0 produced all $c$ updated centroid coordinates in `output.txt`, matching the reference sample outputs within a minor floating-point precision tolerance of `0.01` due to `float` vs. `double` rounding differences.

---

## 10. Building and Running the Map-Reduce Applications

Each module is built independently using the Makefile in that module's directory. Run the build and the executable from the module directory because the applications read `node_list.txt` and the Makefiles use paths relative to the module directories.

### 10.1 Word Count (`word_count/app2.cc`)

From `word_count/`, build the executable with `make` and then follow the template below to run the directory node first and then the worker nodes.

```bash
./app2 <num_workers> <Test_cases/input1.txt> <output.txt>
```

The first argument must equal the number of worker entries before the last (directory) entry in `node_list.txt`. Node 0 writes the final output file. 

### 10.2 K-Means (`k_means/psu_kmeans.cc`)

From `k_means/`, build the executable with `make` and then follow the template below to run the application.

```bash
./psu_kmeans <num_workers> <Testcases/input1.txt> <output.txt>
```

The remaining provided test datasets can be run in the same way