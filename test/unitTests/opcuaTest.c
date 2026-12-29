//
// FILE            opcuaTest.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
#define _GNU_SOURCE                                   // memmem, nftw
#include <arpa/inet.h>                                // htonl, ntohs
#include <ftw.h>                                      // nftw
#include <netinet/in.h>                               // sockaddr_in
#include <pthread.h>                                  // pthread_*
#include <stdarg.h>                                   // va_list
#include <stdio.h>                                    // snprintf, fopen
#include <stdlib.h>                                   // mkdtemp
#include <string.h>                                   // strcpy, strlen, strncmp, strstr
#include <sys/socket.h>                               // socket, bind, getsockname
#include <time.h>                                     // nanosleep
#include <unistd.h>                                   // close

#include <open62541/plugin/log.h>                     // UA_Logger
#include <open62541/server_config_default.h>          // UA_ServerConfig_setMinimal

#include "mocks.h"                                    // *Mock
#include "opcuaTest.h"                                // Own interface

extern void bridgeRegister(BridgeDriver* driverP);

BridgeDriver driver;
UA_Server*   server     = NULL;
int          serverPort = 0;

static char fileDir[64] = "";



static void ms(int n)
{
  struct timespec ts = { n / 1000, (n % 1000) * 1000000L };

  nanosleep(&ts, NULL);
}



// -----------------------------------------------------------------------------
//
// Files, and the driver
//
const char* fileMake(const char* name, const char* content)
{
  static char path[4][256];
  static int  ix = 0;
  char*       p  = path[ix++ % 4];

  if (fileDir[0] == 0)
  {
    strcpy(fileDir, "/tmp/opcuaTestXXXXXX");
    COR_CHECK(mkdtemp(fileDir) != NULL);
  }

  snprintf(p, sizeof(path[0]), "%s/%s", fileDir, name);

  FILE* fP = fopen(p, "w");
  COR_CHECK(fP != NULL);
  fputs(content, fP);
  fclose(fP);
  return p;
}

static int removeOne(const char* path, const struct stat* statP, int type, struct FTW* ftwP)
{
  (void) statP;
  (void) type;
  (void) ftwP;
  return remove(path);
}

void filesEnd(void)
{
  if (strncmp(fileDir, "/tmp/opcuaTest", 14) == 0)
    nftw(fileDir, removeOne, 8, FTW_DEPTH | FTW_PHYS);
  fileDir[0] = 0;
}

int driverStart(const char* member)
{
  static char withPort[8 * 1024];
  static char config[9 * 1024];

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#pragma GCC diagnostic ignored "-Wformat-extra-args"
  snprintf(withPort, sizeof(withPort), member, serverPort);
#pragma GCC diagnostic pop
  snprintf(config, sizeof(config), "{ \"opcua\": %s }", withPort);

  driver            = (BridgeDriver) { 0 };
  driver.abiVersion = BRIDGE_ABI_VERSION;
  bridgeRegister(&driver);

  return driver.init(fileMake("bridges.json", config), &testBroker);
}

void opcuaTestStart(void)
{
  if (server == NULL)
    serverNew();

  serverUp();
  COR_CHECK_INT(driverStart("{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:%d\", \"publishingIntervalMs\": 5, \"samplingIntervalMs\": 5 } }"), BRIDGE_OK);
  COR_CHECK_INT(driver.channelAdd("ns=2;s=Fence", BridgeChannelTopic, BridgeDirectionIn), BRIDGE_OK);
  COR_CHECK(testBrokerAwait("channelStatusIn opcua ns=2;s=Fence 0 -\n", 5000));
  settled();
  testBrokerForget();
}



// -----------------------------------------------------------------------------
//
// The server
//
static pthread_t        serverTid;
static volatile bool    serverRunning = false;
static volatile bool    serverFrozen  = false;
static bool             serverFirst   = true;
static __thread bool    ownWrite      = false;        // a variableSet, not a client's Write
static char             writes[16 * 1024];
static pthread_mutex_t  writesMutex   = PTHREAD_MUTEX_INITIALIZER;

static void noLog(void* context, UA_LogLevel level, UA_LogCategory category, const char* msg, va_list args)
{
  (void) context;
  (void) level;
  (void) category;
  (void) msg;
  (void) args;
}

static UA_Logger quiet = { noLog, NULL, NULL };

static int freePort(void)
{
  struct sockaddr_in addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY) };
  socklen_t          len  = sizeof(addr);
  int                fd   = socket(AF_INET, SOCK_STREAM, 0);

  COR_CHECK_INT(bind(fd, (struct sockaddr*) &addr, sizeof(addr)), 0);
  COR_CHECK_INT(getsockname(fd, (struct sockaddr*) &addr, &len), 0);
  close(fd);
  return ntohs(addr.sin_port);
}

void serverNew(void)
{
  UA_ServerConfig config;

  memset(&config, 0, sizeof(config));
  config.logging = &quiet;
  serverPort     = freePort();
  COR_CHECK_INT(UA_ServerConfig_setMinimal(&config, serverPort, NULL), UA_STATUSCODE_GOOD);
  config.publishingIntervalLimits.min = 5;
  config.samplingIntervalLimits.min   = 5;
  config.tcpReuseAddr                 = true;

  server = UA_Server_newWithConfig(&config);
  COR_CHECK_INT(UA_Server_addNamespace(server, "urn:test"), 2);
  doubleAdd(NULL, "Fence", 0, false);
}

static void* serverLoop(void* arg)
{
  (void) arg;

  while (serverRunning == true)
  {
    if (serverFrozen == false)
      UA_Server_run_iterate(server, false);
    ms(1);
  }

  return NULL;
}

void serverUp(void)
{
  UA_StatusCode sc;

  for (int ix = 0; ((sc = UA_Server_run_startup(server)) != UA_STATUSCODE_GOOD) && (ix < 100); ix++)
    ms(10);

  COR_CHECK_INT(sc, UA_STATUSCODE_GOOD);
  serverRunning = true;
  serverFirst   = false;
  __real_pthread_create(&serverTid, NULL, serverLoop, NULL);
}

void serverDown(void)
{
  serverRunning = false;
  serverFrozen  = false;
  pthread_join(serverTid, NULL);
  UA_Server_run_shutdown(server);
}

void serverEnd(void)
{
  if (serverRunning == true)
    serverDown();
  UA_Server_delete(server);
  server = NULL;
  filesEnd();
}

void serverFreeze(bool freeze)
{
  serverFrozen = freeze;
  ms(5);
}

UA_NodeId nodeId(const char* id)
{
  if (id == NULL)
    return UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);

  return UA_NODEID_STRING(2, (char*) id);
}

void typeAdd(const char* id)
{
  UA_ObjectTypeAttributes attr = UA_ObjectTypeAttributes_default;

  COR_CHECK_INT(UA_Server_addObjectTypeNode(server, nodeId(id), UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE), UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                                            UA_QUALIFIEDNAME(2, (char*) id), attr, NULL, NULL), UA_STATUSCODE_GOOD);
}

void objectAdd(const char* parent, const char* id, UA_UInt32 refType, const char* type)
{
  UA_ObjectAttributes attr = UA_ObjectAttributes_default;
  UA_NodeId           t    = UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE);

  if (type != NULL)
    t = (strcmp(type, "folder") == 0) ? UA_NODEID_NUMERIC(0, UA_NS0ID_FOLDERTYPE) : nodeId(type);

  COR_CHECK_INT(UA_Server_addObjectNode(server, nodeId(id), nodeId(parent), UA_NODEID_NUMERIC(0, (refType == 0) ? UA_NS0ID_ORGANIZES : refType),
                                        UA_QUALIFIEDNAME(2, (char*) id), t, attr, NULL, NULL), UA_STATUSCODE_GOOD);
}

static void written(UA_Server* serverP, const UA_NodeId* sessionId, void* sessionContext, const UA_NodeId* idP, void* nodeContext, const UA_NumericRange* rangeP,
                    const UA_DataValue* valueP)
{
  (void) serverP;
  (void) sessionId;
  (void) sessionContext;
  (void) nodeContext;
  (void) rangeP;
  (void) valueP;

  if (ownWrite == true)
    return;

  char id[256];

  snprintf(id, sizeof(id), "%.*s", (int) idP->identifier.string.length, (char*) idP->identifier.string.data);

  UA_ByteString out = UA_BYTESTRING_NULL;

  UA_encodeJson(valueP->value.data, valueP->value.type, &out, NULL);
  pthread_mutex_lock(&writesMutex);

  int len = strlen(writes);

  snprintf(&writes[len], sizeof(writes) - len, "%s %.*s\n", id, (int) out.length, (char*) out.data);
  pthread_mutex_unlock(&writesMutex);
  UA_ByteString_clear(&out);
}

static UA_DateTime timeOf(void)                       // 2026-10-17T10:00:00Z
{
  return UA_DateTime_fromUnixTime(1792231200);
}

void variableAdd(const char* parent, const char* id, const UA_DataType* typeP, const void* valueP, int n, bool writable)
{
  UA_VariableAttributes attr = UA_VariableAttributes_default;

  if (n < 0)
    UA_Variant_setScalar(&attr.value, (void*) valueP, typeP);
  else
  {
    UA_Variant_setArray(&attr.value, (void*) valueP, n, typeP);
    attr.valueRank = UA_VALUERANK_ANY;
  }

  attr.dataType    = typeP->typeId;
  attr.accessLevel = UA_ACCESSLEVELMASK_READ | ((writable == true) ? UA_ACCESSLEVELMASK_WRITE : 0);

  COR_CHECK_INT(UA_Server_addVariableNode(server, nodeId(id), nodeId(parent), UA_NODEID_NUMERIC(0, (parent == NULL) ? UA_NS0ID_ORGANIZES : UA_NS0ID_HASCOMPONENT),
                                          UA_QUALIFIEDNAME(2, (char*) id), UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr, NULL, NULL), UA_STATUSCODE_GOOD);

  UA_ValueCallback callback = { NULL, written };
  UA_DataValue     dv;

  UA_Server_setVariableNode_valueCallback(server, nodeId(id), callback);

  UA_DataValue_init(&dv);
  dv.value              = attr.value;
  dv.hasValue           = true;
  dv.sourceTimestamp    = timeOf();
  dv.hasSourceTimestamp = true;
  ownWrite              = true;
  COR_CHECK_INT(UA_Server_writeDataValue(server, nodeId(id), dv), UA_STATUSCODE_GOOD);
  ownWrite              = false;
}

void variableSetAt(const char* id, const UA_DataType* typeP, const void* valueP, UA_DateTime at)
{
  UA_DataValue dv;

  UA_DataValue_init(&dv);
  UA_Variant_setScalar(&dv.value, (void*) valueP, typeP);
  dv.hasValue           = true;
  dv.sourceTimestamp    = at;
  dv.hasSourceTimestamp = true;
  ownWrite              = true;
  COR_CHECK_INT(UA_Server_writeDataValue(server, nodeId(id), dv), UA_STATUSCODE_GOOD);
  ownWrite              = false;
}

void variableSet(const char* id, const UA_DataType* typeP, const void* valueP)
{
  variableSetAt(id, typeP, valueP, timeOf());
}

void doubleSet(const char* id, double value)
{
  variableSet(id, &UA_TYPES[UA_TYPES_DOUBLE], &value);
}

void doubleAdd(const char* parent, const char* id, double value, bool writable)
{
  variableAdd(parent, id, &UA_TYPES[UA_TYPES_DOUBLE], &value, -1, writable);
}

const char* serverValue(const char* id)
{
  static char   text[2048];
  UA_Variant    v;
  UA_ByteString out = UA_BYTESTRING_NULL;

  UA_Variant_init(&v);
  COR_CHECK_INT(UA_Server_readValue(server, nodeId(id), &v), UA_STATUSCODE_GOOD);
  UA_encodeJson(v.data, v.type, &out, NULL);
  snprintf(text, sizeof(text), "%.*s", (int) out.length, (char*) out.data);
  UA_ByteString_clear(&out);
  UA_Variant_clear(&v);
  return text;
}

const char* serverWrites(void)
{
  static char copy[sizeof(writes)];

  pthread_mutex_lock(&writesMutex);
  strcpy(copy, writes);
  pthread_mutex_unlock(&writesMutex);
  return copy;
}

bool serverAwaitWrite(const char* id, const char* value)
{
  char line[2048];

  snprintf(line, sizeof(line), "%s %s\n", id, value);

  for (int ix = 0; ix < 3000; ix++)
  {
    if (strstr(serverWrites(), line) != NULL)
      return true;
    ms(1);
  }

  return false;
}

void settled(void)
{
  static int value = 0;

  for (int ix = 0; ix < 3; ix++)
  {
    char text[64];

    doubleSet("Fence", ++value);
    snprintf(text, sizeof(text), "sampleIn opcua ns=2;s=Fence %d ", value);
    COR_CHECK(testBrokerAwait(text, 3000));
  }
}



const char* said(void)
{
  static char out[64 * 1024];
  int         len = 0;

  for (const char* p = testBrokerSaid(); *p != 0;)
  {
    const char* endP = strchr(p, '\n');
    int         n    = endP - p + 1;

    if ((memmem(p, n, "ns=2;s=Fence ", 13) == NULL) && (len + n < (int) sizeof(out)))
    {
      memcpy(&out[len], p, n);
      len += n;
    }

    p = endP + 1;
  }

  out[len] = 0;
  return out;
}



// -----------------------------------------------------------------------------
//
// Memory
//
static int              memoryLeft    = 0;
static bool             memoryClient  = false;
static __thread bool    onTestsThread = false;

static bool allocationFails(void)
{
  if (onTestsThread == memoryClient)
    return false;

  return __atomic_fetch_sub(&memoryLeft, 1, __ATOMIC_ACQ_REL) == 0;
}

static void* mallocFails(size_t size)                  { return allocationFails() ? NULL : __real_malloc(size);     }
static void* callocFails(size_t n, size_t size)        { return allocationFails() ? NULL : __real_calloc(n, size);  }
static void* reallocFails(void* p, size_t size)        { return allocationFails() ? NULL : __real_realloc(p, size); }
static char* strdupFails(const char* s)                { return allocationFails() ? NULL : __real_strdup(s);        }

void memoryFails(int n, bool clientThread)
{
  onTestsThread = true;
  memoryClient  = clientThread;
  __atomic_store_n(&memoryLeft, n, __ATOMIC_RELEASE);
  mallocMock  = mallocFails;
  callocMock  = callocFails;
  reallocMock = reallocFails;
  strdupMock  = strdupFails;
}

bool memoryFailed(void)
{
  return __atomic_load_n(&memoryLeft, __ATOMIC_ACQUIRE) < 0;
}

void memoryBack(void)
{
  mallocMock  = NULL;
  callocMock  = NULL;
  reallocMock = NULL;
  strdupMock  = NULL;
}
