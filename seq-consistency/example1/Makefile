GCC_DIR = /home/software/gcc/gcc-11.3.0
GRPC_DIR = /home/other/CSE511-26/grpc
PKG_CONFIG_PATH := $(GRPC_DIR)/lib/pkgconfig:$(GRPC_DIR)/lib64/pkgconfig

DSM_DIR = ../../dsm
DSM_LIB = $(DSM_DIR)/libpsu_dsm.a

CXX = $(GCC_DIR)/bin/g++
CPPFLAGS += -I$(GRPC_DIR)/include -I$(DSM_DIR)
# -O0 is required so spin-loops like "while (flag == 0);" re-read memory.
CXXFLAGS += -std=c++17 -O0 -g -Wall -pthread

GRPC_LIBS = -lgrpc++ -lgrpc -lgpr -laddress_sorting -lre2 -lcares \
            $(wildcard $(GRPC_DIR)/lib/libupb_*.a) \
            $(filter-out -pthread,$(shell PKG_CONFIG_PATH=$(PKG_CONFIG_PATH) pkg-config --libs --static protobuf)) \
            -lssl -lcrypto -lz
LDFLAGS += -L$(GRPC_DIR)/lib -L$(GRPC_DIR)/lib64 \
           -L$(GCC_DIR)/lib64 -Wl,-rpath,$(GCC_DIR)/lib64 \
           -Wl,-rpath,$(GRPC_DIR)/lib:$(GRPC_DIR)/lib64
LDLIBS += -Wl,--start-group -lgrpc++_reflection $(GRPC_LIBS) -Wl,--end-group -pthread -ldl

PROGS = p1 p2
OBJS = $(PROGS:=.o)

.PHONY: all dsm-lib layout clean
all: $(PROGS)

dsm-lib:
	$(MAKE) -C $(DSM_DIR)

$(OBJS): | dsm-lib

$(PROGS): %: %.o $(DSM_LIB) | dsm-lib
	$(CXX) $(CXXFLAGS) $(LDFLAGS) \
	    -Wl,--whole-archive $(DSM_LIB) -Wl,--no-whole-archive $(LDLIBS) $< -o $@

layout: $(PROGS)
	@for p in $(PROGS); do \
	  A=$$(nm $$p | awk '$$3=="a"{print $$1}'); \
	  E=$$(printf '%016x' $$((0x$$A + 0x2000))); \
	  echo "== $$p: symbols inside registered pages (expect only a and flag)"; \
	  nm -n $$p | awk -v a=$$A -v e=$$E '$$1>=a && $$1<e'; \
	done

clean:
	rm -f $(PROGS) $(OBJS)