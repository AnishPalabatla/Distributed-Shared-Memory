MR_DIR   = ../map_reduce
DSM_DIR  = ../dsm
LOCK_DIR = ../dist_lock
DSM_LIB  = $(DSM_DIR)/libpsu_dsm.a
LOCK_LIB = $(LOCK_DIR)/libpsu_lock.a

GCC_DIR  = /home/software/gcc/gcc-11.3.0
GRPC_DIR = /home/other/CSE511-26/grpc
PKG_CONFIG_PATH := $(GRPC_DIR)/lib/pkgconfig:$(GRPC_DIR)/lib64/pkgconfig

CXX       = $(GCC_DIR)/bin/g++
CPPFLAGS += -I$(GRPC_DIR)/include -I. -I$(MR_DIR) -I$(DSM_DIR) -I$(LOCK_DIR)
CXXFLAGS += -std=c++17 -O0 -g -Wall -pthread

GRPC_LIBS = -lgrpc++ -lgrpc -lgpr -laddress_sorting -lre2 -lcares \
            $(wildcard $(GRPC_DIR)/lib/libupb_*.a) \
            $(filter-out -pthread,$(shell PKG_CONFIG_PATH=$(PKG_CONFIG_PATH) pkg-config --libs --static protobuf)) \
            -lssl -lcrypto -lz
LDFLAGS += -L$(GRPC_DIR)/lib -L$(GRPC_DIR)/lib64 \
           -L$(GCC_DIR)/lib64 -Wl,-rpath,$(GCC_DIR)/lib64 \
           -Wl,-rpath,$(GRPC_DIR)/lib:$(GRPC_DIR)/lib64
LDLIBS  += -Wl,--start-group -lgrpc++_reflection $(GRPC_LIBS) -Wl,--end-group -pthread -ldl

PROG = psu_kmeans
SRCS = psu_kmeans.cc $(MR_DIR)/psu_mr.cc

.PHONY: all clean
all: $(PROG)

$(PROG): $(SRCS)
	$(MAKE) -C $(DSM_DIR) libpsu_dsm.a
	$(MAKE) -C $(LOCK_DIR) libpsu_lock.a
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $(SRCS) \
	    -Wl,--whole-archive $(DSM_LIB) -Wl,--no-whole-archive \
	    $(LOCK_LIB) $(LDLIBS) -o $@

clean:
	rm -f $(PROG)