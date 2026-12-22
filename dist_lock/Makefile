GCC_DIR = /home/software/gcc/gcc-11.3.0
GRPC_DIR = /home/other/CSE511-26/grpc
PKG_CONFIG_PATH := $(GRPC_DIR)/lib/pkgconfig:$(GRPC_DIR)/lib64/pkgconfig

CXX = $(GCC_DIR)/bin/g++
CPPFLAGS += -I$(GRPC_DIR)/include -I.
CXXFLAGS += -std=c++17 -O0 -g -Wall -pthread

GRPC_LIBS = -lgrpc++ -lgrpc -lgpr -laddress_sorting -lre2 -lcares \
            $(wildcard $(GRPC_DIR)/lib/libupb_*.a) \
            $(filter-out -pthread,$(shell PKG_CONFIG_PATH=$(PKG_CONFIG_PATH) pkg-config --libs --static protobuf)) \
            -lssl -lcrypto -lz
LDFLAGS += -L$(GRPC_DIR)/lib -L$(GRPC_DIR)/lib64 \
           -L$(GCC_DIR)/lib64 -Wl,-rpath,$(GCC_DIR)/lib64 \
           -Wl,-rpath,$(GRPC_DIR)/lib:$(GRPC_DIR)/lib64
LDLIBS += -Wl,--start-group -lgrpc++_reflection $(GRPC_LIBS) -Wl,--end-group -pthread -ldl

PROTO_GEN = psu_lock.pb.cc psu_lock.pb.h psu_lock.grpc.pb.cc psu_lock.grpc.pb.h
OBJS = psu_lock.o psu_lock.pb.o psu_lock.grpc.pb.o
TESTS = $(basename $(wildcard test*.cc))

.PHONY: all proto clean
all: libpsu_lock.a $(TESTS)

proto: $(PROTO_GEN)

psu_lock.pb.cc: psu_lock.proto
	$(GRPC_DIR)/bin/protoc -I. --cpp_out=. $<
	$(GRPC_DIR)/bin/protoc -I. --grpc_out=. --plugin=protoc-gen-grpc=$(GRPC_DIR)/bin/grpc_cpp_plugin $<

psu_lock.pb.h psu_lock.grpc.pb.cc psu_lock.grpc.pb.h: psu_lock.pb.cc

%.o: %.cc | $(PROTO_GEN) psu_lock.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

libpsu_lock.a: $(OBJS)
	ar rcs $@ $^

$(TESTS): %: %.cc libpsu_lock.a
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< libpsu_lock.a $(LDFLAGS) $(LDLIBS) -o $@

clean:
	rm -f *.o libpsu_lock.a $(TESTS) $(PROTO_GEN)