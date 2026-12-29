#
# FILE            makefile
#
# Copyright 2026 Seamware
# SPDX-License-Identifier: Apache-2.0
#
# corOpcuaBridge is a bridge PLUGIN - opcua.so, dlopen'd by the broker, linked by nothing. A bridge
# lives in a repo of its own, as corMqttBridge and corModbusBridge do: the broker's tree does not grow
# one directory, or one library, per protocol it can speak.
#
PLUGIN        = opcua.so
CC            = gcc

#
# Where the cor-lib headers are - corBridge, corArgs, corLog, corAlloc, corJson, corTree - in the
# sibling layout every cor repo builds against: <COR_LIBS>/corBridge/BridgeDriver.h, ...
#
#   a workstation    the parent of this checkout (~/git/...) - the default
#   CI               <workspace>/stack/... (corLibs' bootstrap.sh clones them there)
#   coraine-dev      the source of the installed broker, /usr/share/coraine/src/coraine-src.tar.xz -
#                    unpacked into .coraine-src/ on the first build when there are no siblings
#
COR_LIBS         ?= ..
CORAINE_SRC_TAR  ?= /usr/share/coraine/src/coraine-src.tar.xz
PLUGIN_DIR       ?= /opt/seamware/plugins/bridge

ifeq ($(wildcard $(COR_LIBS)/corBridge/BridgeDriver.h),)
ifneq ($(wildcard $(CORAINE_SRC_TAR)),)
COR_LIBS      := .coraine-src
endif
endif

INCLUDE       = -I$(COR_LIBS)
#
# -fvisibility=hidden: the .so exports bridgeRegister and nothing else (it says so where it is defined)
#
CFLAGS        = -std=gnu11 -O2 -Wall -Werror -fPIC -fvisibility=hidden $(INCLUDE) -MMD -MP

#
# BUILD - debug (the default) or release, as every cor lib; corLibs passes it down.
# Traces (COR_T) are compiled in for a debug build only - see corLog.h.
#
BUILD        ?= debug

ifeq ($(BUILD),debug)
CFLAGS       += -DCOR_T_ON
endif

#
# The broker is linked rdynamic, so corLog, corAlloc, corJson and corTree resolve from the running
# process at dlopen - a plugin is built against the headers of the broker it is loaded into. Only the
# transport's own library is linked here.
#
# open62541 is the one library linked here - the distribution's: libopen62541-1.4-dev (Ubuntu 26.04,
# Debian 13; Ubuntu 24.04 has no package, and no OPC UA bridge). OPEN62541=<dir> takes the headers and the
# library from <dir>/usr/include and <dir>/usr/lib/x86_64-linux-gnu instead (a package unpacked there).
#
OPEN62541    ?=
ifneq ($(OPEN62541),)
INCLUDE      += -I$(OPEN62541)/usr/include
O62541_LIB    = -L$(OPEN62541)/usr/lib/x86_64-linux-gnu -Wl,-rpath,$(abspath $(OPEN62541))/usr/lib/x86_64-linux-gnu
endif

LIBS          = $(O62541_LIB) -lopen62541 -lpthread

SOURCES       = src/opcuaRegister.c src/opcuaTransport.c src/opcuaSecurity.c
OBJS          = $(SOURCES:.c=.o)
DEPS          = $(SOURCES:.c=.d)

all: $(PLUGIN)

$(PLUGIN): $(OBJS)
	$(CC) -shared $(OBJS) -o $(PLUGIN) $(LIBS)

#
# The objects sit beside the sources, one flavour at a time: .flags holds the compile line they were
# built with, and a different one (BUILD=release after a debug build) rebuilds them instead of
# installing the other flavour's.
#
.flags: FORCE
	@echo '$(CFLAGS)' | cmp -s - $@ || echo '$(CFLAGS)' > $@

FORCE:

%.o: %.c .flags | $(COR_LIBS)/corBridge/BridgeDriver.h
	$(CC) $(CFLAGS) -c $< -o $@

#
# No sibling headers: the coraine-dev source, or say how to get one
#
$(COR_LIBS)/corBridge/BridgeDriver.h:
	@if [ "$(COR_LIBS)" = ".coraine-src" ]; then \
	  echo "unpacking $(CORAINE_SRC_TAR) into .coraine-src/"; \
	  mkdir -p .coraine-src && tar -xJf $(CORAINE_SRC_TAR) -C .coraine-src --strip-components=1; \
	else \
	  echo "no $(COR_LIBS)/corBridge/BridgeDriver.h - clone the cor libs beside this repo (corLibs: ./bootstrap.sh)," >&2; \
	  echo "install coraine-dev, or name the directory that holds them: make COR_LIBS=<dir>" >&2; \
	  exit 1; \
	fi

#
# server - the tests' OPC UA server (test/opcuaTestServer.c): a press, a tank, values to change and to write
#
TEST_SERVER   = test/opcuaTestServer

server: $(TEST_SERVER)

$(TEST_SERVER): test/opcuaTestServer.c .flags
	$(CC) -std=gnu11 -O2 -Wall -Werror $(INCLUDE) $< -o $@ $(LIBS)

install: all
	mkdir -p $(PLUGIN_DIR)
	cp -p $(PLUGIN) $(PLUGIN_DIR)/.$(PLUGIN).new && mv -f $(PLUGIN_DIR)/.$(PLUGIN).new $(PLUGIN_DIR)/$(PLUGIN)   # a rename: a running broker keeps the file it mapped

di: install
ci: clean install

#
# contract - does this still satisfy corBridge's BridgeDriver.h? opcuaRegister.c is the file that fills
# in the BridgeDriver struct, and it includes no transport header: it compiles where the transport
# library is not installed.
#
contract: | $(COR_LIBS)/corBridge/BridgeDriver.h
	@$(CC) -std=gnu11 -Wall -Werror -fPIC -I$(COR_LIBS) -c src/opcuaRegister.c -o /tmp/corOpcuaBridge-contract.o
	@rm -f /tmp/corOpcuaBridge-contract.o
	@echo "corOpcuaBridge: contract OK - BridgeDriver.h is still satisfied"

#
# test - the functional tests in test/funcTests/cases: a broker (coraine on PATH) loads this build of
# the plugin, on a port of its own. corTest is the cor stack's test runner (corLibs/bin, or the corTest
# directory of the coraine-dev source).
#
CORTEST      ?= $(shell command -v corTest || echo $(COR_LIBS)/corTest/corTest)

# COR_TEST_NO_REAP=on: corTest's start-up reaping (killall -9 coraine, and coraine's mock clients) is
# for coraine's own suite - here it would take down every broker on the host. These tests stop their
# own broker by pid.
#
test: all server
	COR_TEST_NO_REAP=on $(CORTEST) --noColor

#
# The unit tests - test/unitTests/<source>Test.c, one per source file: the plugin's sources with the broker's side of the
# contract played by corBridge's bridgeTestBroker.c, and the runner of every cor library, corBase's corUnitTest.c.
# test/unitTests/mocks.h names the system's functions that a test can replace: the linker sends the calls to them.
# They need the cor libs as siblings, built (corLibs' bootstrap.sh).
#
# unit            build and run them; T="<text> ..." - only those with the text in their name
# unit-san        under the address and undefined-behaviour sanitizers
# unit-valgrind   under valgrind: an error or a leak fails the test it is in
# coverage        the lines of each source file, and how many of them the unit tests and the functional tests ran together.
#                 The counts are kept in obj/cov, and add up from one run to the next while a source stays as it is
#
# Under valgrind an OPC UA server takes 12 s to start (open62541 fills in its namespace 0), and a test has 20: unless T says
# otherwise, only the tests that have no server. The others are for the sanitizers
#
VALGRIND_T     = registerFills aFileWithNoServer aServerThatCannotBeUsed bridgesThatCannotBeMade opcuaSecurityTest
UNIT_DIR      ?= obj/unit
UNIT_CFLAGS   ?= -DCOR_T_ON -U_FORTIFY_SOURCE
UNIT_TEST      = $(UNIT_DIR)/unitTest
UNIT_SOURCES   = $(wildcard test/unitTests/*.c)
UNIT_OBJECTS   = $(SOURCES:%.c=$(UNIT_DIR)/%.o) $(UNIT_SOURCES:%.c=$(UNIT_DIR)/%.o) $(UNIT_DIR)/corUnitTest.o $(UNIT_DIR)/bridgeTestBroker.o
UNIT_LIBS      = $(foreach l,corJson corTree corAlloc corLog corHash corBase,$(COR_LIBS)/$(l)/lib$(l).a) $(LIBS) -lm
UNIT_MOCKS     = $(shell awk -F', *' '/^COR_MOCK/ { print $$2 }' test/unitTests/mocks.h)

$(UNIT_DIR)/.flags: FORCE
	@mkdir -p $(@D)
	@echo '$(CC) $(CFLAGS) $(UNIT_CFLAGS)' | cmp -s - $@ || echo '$(CC) $(CFLAGS) $(UNIT_CFLAGS)' > $@

$(UNIT_DIR)/%.o: %.c $(UNIT_DIR)/.flags
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(UNIT_CFLAGS) -c $< -o $@

$(UNIT_DIR)/corUnitTest.o: $(COR_LIBS)/corBase/corUnitTest.c $(UNIT_DIR)/.flags
	$(CC) $(CFLAGS) $(UNIT_CFLAGS) -D_GNU_SOURCE -c $< -o $@

$(UNIT_DIR)/bridgeTestBroker.o: $(COR_LIBS)/corBridge/bridgeTestBroker.c $(UNIT_DIR)/.flags
	$(CC) $(CFLAGS) $(UNIT_CFLAGS) -c $< -o $@

$(UNIT_TEST): $(UNIT_OBJECTS)
	$(CC) $(UNIT_CFLAGS) -o $@ $(UNIT_OBJECTS) $(UNIT_LIBS) $(UNIT_MOCKS:%=-Wl,--wrap=%)

$(UNIT_DIR)/$(PLUGIN): $(SOURCES:%.c=$(UNIT_DIR)/%.o)
	$(CC) $(UNIT_CFLAGS) -shared -o $@ $^ $(LIBS)

unit: $(UNIT_TEST)
	$(UNIT_TEST) $(T)

unit-san:
	$(MAKE) UNIT_DIR=obj/san UNIT_CFLAGS="-DCOR_T_ON -g -U_FORTIFY_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=undefined" unit

unit-valgrind: $(UNIT_TEST)
	COR_TREE_HEAP=malloc valgrind -q --fair-sched=yes --suppressions=test/unitTests/valgrind.supp --leak-check=full --errors-for-leak-kinds=definite,indirect --error-exitcode=9 $(UNIT_TEST) $(or $(T),$(VALGRIND_T))

coverage: $(TEST_SERVER)
	$(MAKE) UNIT_DIR=obj/cov UNIT_CFLAGS="-DCOR_T_ON -U_FORTIFY_SOURCE --coverage -O0" obj/cov/unitTest obj/cov/$(PLUGIN)
	obj/cov/unitTest > obj/cov/unit.log || { cat obj/cov/unit.log; exit 1; }
	OPCUA_PLUGIN=$(CURDIR)/obj/cov/$(PLUGIN) COR_TEST_NO_REAP=on $(CORTEST) --noColor > obj/cov/funcTests.log || { cat obj/cov/funcTests.log; exit 1; }
	@for f in $(SOURCES); do                                                                     \
	   gcov -n -o obj/cov/$${f%.c}.o $$f 2> /dev/null | grep -A1 "^File '$$f'" |                 \
	   sed -n "s;^Lines executed:\([0-9.]*\)% of \([0-9]*\);\1 \2 $$f;p";                        \
	 done | awk '{ printf "%6.1f %% %5d  %s\n", $$1, $$2, $$3; hit += $$1 * $$2 / 100; all += $$2 }  \
	             END { if (all > 0) printf "%6.1f %% %5d  all\n", 100 * hit / all, all }'

clean:
	rm -f src/*.o src/*.d *.so *~ .flags $(TEST_SERVER)

-include $(DEPS) $(UNIT_OBJECTS:.o=.d)

.PHONY: all install di ci clean contract test server unit unit-san unit-valgrind coverage FORCE
