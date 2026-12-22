GCC_DIR = /home/software/gcc/gcc-11.3.0
GRPC_DIR = /home/other/CSE511-26/grpc

CXX = $(GCC_DIR)/bin/g++
CPPFLAGS += -I$(GRPC_DIR)/include -I.
CXXFLAGS += -std=c++17 -O0 -g -Wall -pthread

PROTO_GEN = psu_dsm.pb.cc psu_dsm.pb.h psu_dsm.grpc.pb.cc psu_dsm.grpc.pb.h
OBJS = psu_dsm_system.o psu_dsm.pb.o psu_dsm.grpc.pb.o

.PHONY: all proto clean
all: libpsu_dsm.a

proto: $(PROTO_GEN)

psu_dsm.pb.cc: psu_dsm.proto
	$(GRPC_DIR)/bin/protoc -I. --cpp_out=. $<
	$(GRPC_DIR)/bin/protoc -I. --grpc_out=. --plugin=protoc-gen-grpc=$(GRPC_DIR)/bin/grpc_cpp_plugin $<

%.o: %.cc | $(PROTO_GEN) psu_dsm_system.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

libpsu_dsm.a: $(OBJS)
	ar rcs $@ $^

clean:
	rm -f *.o libpsu_dsm.a $(PROTO_GEN)