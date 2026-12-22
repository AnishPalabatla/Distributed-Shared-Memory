GCC_DIR = /home/software/gcc/gcc-11.3.0
GRPC_DIR = /home/other/CSE511-26/grpc
PKG_CONFIG_PATH := $(GRPC_DIR)/lib/pkgconfig:$(GRPC_DIR)/lib64/pkgconfig

CXX = $(GCC_DIR)/bin/g++
CPPFLAGS += -I$(GRPC_DIR)/include -I../dsm -I../dist_lock
CXXFLAGS += -std=c++17 -O0 -g -Wall -pthread

GRPC_LIBS = -lgrpc++ -lgrpc -lgpr -laddress_sorting -lre2 -lcares \
            $(wildcard $(GRPC_DIR)/lib/libupb_*.a) \
            $(filter-out -pthread,$(shell PKG_CONFIG_PATH=$(PKG_CONFIG_PATH) pkg-config --libs --static protobuf)) \
            -lssl -lcrypto -lz
LDFLAGS += -L$(GRPC_DIR)/lib -L$(GRPC_DIR)/lib64 \
           -L$(GCC_DIR)/lib64 -Wl,-rpath,$(GCC_DIR)/lib64 \
           -Wl,-rpath,$(GRPC_DIR)/lib:$(GRPC_DIR)/lib64
LDLIBS += -Wl,--start-group -lgrpc++_reflection $(GRPC_LIBS) -Wl,--end-group -pthread -ldl

LIBS = ../dsm/libpsu_dsm.a ../dist_lock/libpsu_lock.a

.PHONY: all libs layout clean
all: app1

libs:
	$(MAKE) -C ../dsm libpsu_dsm.a
	$(MAKE) -C ../dist_lock libpsu_lock.a

app1.o: | libs

app1: app1.o $(LIBS) | libs
	$(CXX) $(CXXFLAGS) $(LDFLAGS) \
	    -Wl,--whole-archive $(LIBS) -Wl,--no-whole-archive $(LDLIBS) app1.o -o $@

layout: app1
	nm -n app1 | grep -E ' (global_array|partition_num)$$'

clean:
	rm -f app1 app1.o