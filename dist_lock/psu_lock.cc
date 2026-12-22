#include "psu_lock.h"

#include <grpcpp/grpcpp.h>
#include "psu_lock.grpc.pb.h"

#include <unistd.h>
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace std;

const int PORT = 50051;
const int MAX_LOCKS = 10;
const int MAX_NODES = 10;

struct Lock {
    mutex m;
    condition_variable cv;
    uint64_t myseqno = 0;
    uint64_t highestseqno = 0;
    bool requesting_cs = false;
    int replies = 0;
    bool deferred[MAX_NODES] = {};
};

Lock locks[MAX_LOCKS];
vector<string> hosts;
vector<unique_ptr<lock::LockService::Stub>> stubs;
int my_id = -1;
FILE* lock_rpc_log = nullptr;
bool initialized = false;

void log_rpc(int to, const char* function, unsigned int lockno) {
    fprintf(lock_rpc_log, "----RPC call from %s to %s for %s with arguments %d ----\n",
            hosts[my_id].c_str(), hosts[to].c_str(), function, (int)lockno);
    fflush(lock_rpc_log);
}

void send_request(int to, unsigned int lockno, uint64_t seqno) {
    lock::LockReq req;
    lock::Ack ack;
    grpc::ClientContext ctx;
    req.set_lockno(lockno);
    req.set_seqno(seqno);
    req.set_node(my_id);
    ctx.set_wait_for_ready(true);

    log_rpc(to, "RecvRequest", lockno);
    grpc::Status status = stubs[to]->RecvRequest(&ctx, req, &ack);
}

void send_reply(int to, unsigned int lockno) {
    lock::LockReply reply;
    lock::Ack ack;
    grpc::ClientContext ctx;
    reply.set_lockno(lockno);
    reply.set_node(my_id);
    ctx.set_wait_for_ready(true);

    log_rpc(to, "RecvReply", lockno);
    grpc::Status status = stubs[to]->RecvReply(&ctx, reply, &ack);
}


class LockServiceImpl final : public lock::LockService::Service {
    grpc::Status RecvRequest(grpc::ServerContext* ctx, const lock::LockReq* req, lock::Ack* ack) override {
        unsigned int lockno = req->lockno();
        uint64_t k = req->seqno();
        int j = req->node();
        Lock& L = locks[lockno];

        bool defer;
        {
            lock_guard<mutex> guard(L.m);
            L.highestseqno = max(L.highestseqno, k);
            defer = L.requesting_cs && (k > L.myseqno || (k == L.myseqno && j > my_id));
            if (defer) L.deferred[j] = true;
        }

        if (!defer) send_reply(j, lockno);
        return grpc::Status::OK;
    }

    grpc::Status RecvReply(grpc::ServerContext* ctx, const lock::LockReply* reply, lock::Ack* ack) override {
        Lock& L = locks[reply->lockno()];
        {
            lock_guard<mutex> guard(L.m);
            L.replies++;
        }
        L.cv.notify_all();
        return grpc::Status::OK;
    }
};

LockServiceImpl service;
unique_ptr<grpc::Server> server;


void psu_init_lock(unsigned int lockno) {
    if(initialized) return;
    initialized = true;
    
    ifstream in("node_list.txt");
    string line;
    while (getline(in, line)) {
        if (!line.empty()) hosts.push_back(line);
    }
    if (hosts.size() < 2) {
        cerr << "node_list.txt must contain at least one worker and the directory server (last line)" << endl;
        exit(1);
    }
    hosts.pop_back();

    // Find our own id: the position of our hostname in the list.
    char name[256];
    gethostname(name, sizeof(name));
    for (int i = 0; i < (int)hosts.size(); i++) {
        if (hosts[i].find(name) == 0) {
            my_id = i;
            break;
        }
    }
    // If not found, exit.
    if (my_id == -1) {
        cout << "This machine (" << name << ") is not present in node_list.txt" << endl;
        exit(1);
    }

    lock_rpc_log = fopen(("lock-rpc-log-file" + to_string(my_id) + ".txt").c_str(), "w");

    grpc::ServerBuilder builder;
    builder.AddListeningPort("0.0.0.0:" + to_string(PORT), grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    server = builder.BuildAndStart();

    //create separate GRPC clients to send requests/replies to other nodes
    for (int i = 0; i < (int)hosts.size(); i++) {
        string address = hosts[i] + ":" + to_string(PORT);
        stubs.push_back(lock::LockService::NewStub(grpc::CreateChannel(address, grpc::InsecureChannelCredentials())));
    }
}


void psu_mutex_lock(unsigned int lockno) {
    Lock& L = locks[lockno];
    uint64_t seqno;
    {
        lock_guard<mutex> guard(L.m);
        L.requesting_cs = true;
        L.myseqno = L.highestseqno + 1;
        L.replies = 0;
        seqno = L.myseqno;
    }

    for (int i = 0; i < (int)hosts.size(); i++) {
        if (i != my_id) send_request(i, lockno, seqno);
    }

    unique_lock<mutex> guard(L.m);
    while (L.replies < (int)hosts.size() - 1) {
        L.cv.wait(guard);
    }
}


void psu_mutex_unlock(unsigned int lockno) {
    Lock& L = locks[lockno];
    bool to_reply[MAX_NODES];
    {
        lock_guard<mutex> guard(L.m);
        L.requesting_cs = false;
        for (int i = 0; i < (int)hosts.size(); i++) {
            to_reply[i] = L.deferred[i];
            L.deferred[i] = false;
        }
    }

    for (int i = 0; i < (int)hosts.size(); i++) {
        if (to_reply[i]) send_reply(i, lockno);
    }
}