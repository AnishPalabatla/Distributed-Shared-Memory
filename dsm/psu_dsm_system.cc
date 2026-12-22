#include "psu_dsm_system.h"

#include <grpcpp/grpcpp.h>
#include "psu_dsm.grpc.pb.h"

#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace std;

int node_id = -1;
int dir_id = -1;
FILE* dsm_rpc_log = nullptr;
bool started = false;
const int PORT = 50053, INVALID = 0, RO = 1, RW = 2; 
const uintptr_t PAGE_SIZE = 4096;
const int64_t HEAP_PAGES = 512;
const uintptr_t HEAP_SIZE = HEAP_PAGES * PAGE_SIZE;

vector<string> nodes; 

struct Page {
    mutex m;
    condition_variable cv;
    vector<int> state = vector<int>(nodes.size(), INVALID);
    bool busy = false;
};

unique_ptr<dsm::Directory::Stub> dir_stub;
vector<unique_ptr<dsm::Node::Stub>> node_stubs;
unique_ptr<grpc::Server> node_server;

uintptr_t heap_base = 0;
uint64_t heap_next = 0;
vector<uintptr_t> page_addrs;
map<int64_t, Page> pages;
map<string, uint64_t> names;
mutex dir_table_m;


uintptr_t page_addr(int64_t id) {
    if (id < HEAP_PAGES) return heap_base + (uintptr_t)id * PAGE_SIZE;
    return page_addrs.at(id - HEAP_PAGES);
}

int64_t page_id(uintptr_t addr) {
    if(addr >= heap_base && addr < heap_base + HEAP_SIZE) {
        return (int64_t) ((addr - heap_base) / PAGE_SIZE);
    }
    for(int64_t i = 0; i < (int64_t)page_addrs.size(); i++) {
        if(page_addrs[i] == addr) return HEAP_PAGES + i;
    } 
    cerr << "Access to unshared address" << (void*)addr << endl;
    exit(1);
} 

Page& get_page(int64_t id) {
    lock_guard<mutex> lock(dir_table_m);
    return pages[id];
}

Page& lock_and_get_page(uint64_t id) {
    Page &p = get_page(id);
    unique_lock<mutex> lock(p.m);
    while(p.busy) p.cv.wait(lock);
    p.busy = true;
    return p;
}

void log_rpc(int to, const char* function, void *arg) {
  fprintf(dsm_rpc_log, "----RPC call from %s to %s for %s with arguments %p ----\n",
          nodes[node_id].c_str(), nodes[to].c_str(), function, arg);
  fflush(dsm_rpc_log);
}


class DirectoryImpl final : public dsm::Directory::Service {

    grpc::Status Alloc(grpc::ServerContext* context, const dsm::AllocReq* request, dsm::AllocReply* reply) override {
        lock_guard<mutex> lock(dir_table_m);
        if (names.count(request->name()) == 0) {
            uint64_t aligned = (request->size() + PAGE_SIZE - 1) / PAGE_SIZE * PAGE_SIZE;
            names[request->name()] = heap_next;
            heap_next += aligned;
        }
        reply->set_addr(names[request->name()]);
        return grpc::Status::OK;
    }
    
    grpc::Status RegisterSegment(grpc::ServerContext* ctx, const dsm::SegReq* request, dsm::SegReply* reply) override {
        lock_guard<mutex> lock(dir_table_m);
        bool present = pages.count(request->start()) != 0;
        if (!present) {
            for (int64_t i = (int64_t)request->start(); i < (int64_t)(request->start() + request->size()); i++) {
                pages[i].state[request->node()] = RW;
            }
        }
        reply->set_first(!present);
        return grpc::Status::OK;
    }

    grpc::Status ReadRequest(grpc::ServerContext *context, const dsm::PageReq *request, dsm::PageReply *reply) override {
        // lookup the page from dir table and acquire page lock
        int64_t page_id = request->page();
        Page &p = lock_and_get_page(page_id);

        // check which node has the page requested
        int holder = -1;
        for(int i=0; i<dir_id; i++) {
            if(p.state[i] != INVALID){
                holder = i;
                break;
            }
        }
        if(holder == -1) {
            reply->set_data(string(PAGE_SIZE, '\0'));
        } else {
            //send forward read request
            dsm::ForwardReq forward_req;
            grpc::ClientContext ctx;
            forward_req.set_page(page_id);
            ctx.set_wait_for_ready(true);

            log_rpc(holder, "ForwardRead", (void*)page_id);
            node_stubs[holder]->ForwardRead(&ctx, forward_req, reply);
            if(p.state[holder] == RW) p.state[holder] = RO;
        }

        p.state[request->node()] = RO;
        return grpc::Status::OK;
    }

    grpc::Status WriteRequest(grpc::ServerContext *context, const dsm::PageReq *request, dsm::PageReply *reply) override {
        // lookup the page from dir table and acquire page lock
        int64_t page_id = request->page();
        Page &p = lock_and_get_page(page_id);

        dsm::PageReply dummy;
        dsm::InvalidateReq invalidate_req;
        invalidate_req.set_page(page_id);
        bool local_copy = p.state[request->node()] != INVALID;
        bool got_page_data = false;
        for(int i=0; i<dir_id; i++) {
            if(i != (int)request->node() && p.state[i] != INVALID){
                bool send_data = !local_copy && !got_page_data;
                invalidate_req.set_send_data(send_data);
                grpc::ClientContext ctx;
                ctx.set_wait_for_ready(true);

                log_rpc(i, "Invalidate", (void*)page_id);
                node_stubs[i]->Invalidate(&ctx, invalidate_req, send_data ? reply : &dummy);

                if(send_data) got_page_data = true;
                p.state[i] = INVALID;
            }
        }
        // new heap page
        if(!local_copy && !got_page_data) {
            reply->set_data(string(PAGE_SIZE, '\0'));
        }
        p.state[request->node()] = RW;
        return grpc::Status::OK;
    }

    grpc::Status ReleaseLock(grpc::ServerContext *context, const dsm::PageReq *request, dsm::Ack *ack) override {
        Page &p = get_page(request->page());
        {
            lock_guard<mutex> lock(p.m);
            p.busy = false;
        }
        p.cv.notify_one();
        return grpc::Status::OK;
    }
};


class NodeImpl final : public dsm::Node::Service {
    grpc::Status ForwardRead(grpc::ServerContext *context, const dsm::ForwardReq *request, dsm::PageReply *reply) override {
        void* addr = (void*)page_addr(request->page());
        mprotect(addr, PAGE_SIZE, PROT_READ);
        reply->set_data(addr, PAGE_SIZE);
        return grpc::Status::OK;
    }

    grpc::Status Invalidate(grpc::ServerContext *context, const dsm::InvalidateReq *request, dsm::PageReply *reply) override {
        void* addr = (void*)page_addr(request->page());
        if(request->send_data()) reply->set_data(addr, PAGE_SIZE);
        mprotect(addr, PAGE_SIZE, PROT_NONE);
        return grpc::Status::OK;
    }
};

NodeImpl node_service;

void fault_handler(int sig, siginfo_t *info, void *ucontext) {
    uintptr_t page_addr = (((uintptr_t)info->si_addr) / PAGE_SIZE) * PAGE_SIZE;
    ucontext_t *context = (ucontext_t*)ucontext;
    bool write_req = context->uc_mcontext.gregs[REG_ERR] & 0x2;

    dsm::PageReq request;
    dsm::PageReply reply;
    request.set_page(page_id(page_addr));
    request.set_node(node_id);
    {
        grpc::ClientContext ctx;
        ctx.set_wait_for_ready(true);
        log_rpc(dir_id, write_req ? "WriteRequest" : "ReadRequest", (void*)page_addr);
        write_req ? dir_stub->WriteRequest(&ctx, request, &reply) : dir_stub->ReadRequest(&ctx, request, &reply);
    }
    if(!reply.data().empty()) {
        mprotect((void*)page_addr, PAGE_SIZE, PROT_READ | PROT_WRITE);
        memcpy((void*)page_addr, reply.data().data(), PAGE_SIZE);
    }
    mprotect((void*)page_addr, PAGE_SIZE, write_req ? (PROT_READ | PROT_WRITE) : PROT_READ);

    dsm::Ack ack;
    grpc::ClientContext ctx;
    ctx.set_wait_for_ready(true);
    log_rpc(dir_id, "ReleaseLock", (void*)page_addr);
    dir_stub->ReleaseLock(&ctx, request, &ack);
}

void psu_dsm_init(){
    if(started) return;
    started = true;

    ifstream in("node_list.txt");
    string line;
    while (getline(in, line)) {
        if (!line.empty()) nodes.push_back(line);
    }
    dir_id = nodes.size() - 1;

    // Find our own id: the position of our hostname in the list.
    char name[256];
    gethostname(name, sizeof(name));
    for (int i = 0; i <= dir_id; i++) {
        if (nodes[i].find(name) == 0) {
            node_id = i;
            break;
        }
    }
    // If not found, exit.
    if (node_id == -1) {
        cout << "This machine (" << name << ") is not present in node_list.txt" << endl;
        exit(1);
    }

    // Create the RPC log file.
    dsm_rpc_log = fopen(("dsm-rpc-log-file" + to_string(node_id) + ".txt").c_str(), "w");

    //Create all stubs: node -> dir, node/dir -> node
    dir_stub = dsm::Directory::NewStub(grpc::CreateChannel(
        nodes[dir_id] + ":" + to_string(PORT), grpc::InsecureChannelCredentials()));
    for (int i = 0; i < dir_id; i++) {
        node_stubs.push_back(dsm::Node::NewStub(grpc::CreateChannel(
            nodes[i] + ":" + to_string(PORT), grpc::InsecureChannelCredentials())));
    }

    if(node_id == dir_id) {// directory node, start server and listen to requests from other nodes
        static DirectoryImpl dir_service;
        grpc::ServerBuilder builder;
        builder.AddListeningPort("0.0.0.0:" + to_string(PORT),
                    grpc::InsecureServerCredentials());
        builder.RegisterService(&dir_service);
        unique_ptr<grpc::Server> dir_server = builder.BuildAndStart();
        dir_server->Wait();
    }

    grpc::ServerBuilder builder;
    builder.AddListeningPort("0.0.0.0:" + to_string(PORT),
                grpc::InsecureServerCredentials());
    builder.RegisterService(&node_service);
    node_server = builder.BuildAndStart();

    heap_base = (uintptr_t) mmap(nullptr, HEAP_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = fault_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
}

psu_dsm_ptr_t psu_dsm_malloc(char* name, size_t size){
    psu_dsm_init();

    dsm::AllocReq request;
    dsm::AllocReply reply;
    grpc::ClientContext ctx;
    request.set_name(name);
    request.set_size(size);
    ctx.set_wait_for_ready(true);

    log_rpc(dir_id, "Alloc", (void*)size);
    dir_stub->Alloc(&ctx, request, &reply);

    return (psu_dsm_ptr_t)(heap_base + reply.addr());
}

void psu_dsm_register_datasegment(void* psu_ds_start, size_t psu_ds_size){
    psu_dsm_init();

    uint64_t npages = psu_ds_size / PAGE_SIZE;
    int64_t first_page = HEAP_PAGES + (int)page_addrs.size();
    for(uint64_t i=0; i<npages; i++){
        page_addrs.push_back((uintptr_t)psu_ds_start + i * PAGE_SIZE);
    }

    dsm::SegReq request;
    dsm::SegReply reply;
    grpc::ClientContext ctx;
    request.set_start(first_page);
    request.set_size(npages);
    request.set_node(node_id);
    ctx.set_wait_for_ready(true);

    log_rpc(dir_id, "RegisterSegment", psu_ds_start);
    dir_stub->RegisterSegment(&ctx, request, &reply);

    if (!reply.first()) mprotect(psu_ds_start, psu_ds_size, PROT_NONE);
}