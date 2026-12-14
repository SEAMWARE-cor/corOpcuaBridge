//
// FILE            opcuaRegister.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// The opcua bridge - the SEAM: what the broker calls, and the one symbol it looks for (bridgeRegister).
// The contract is corBridge's BridgeDriver.h (broker -> plugin) and BridgeBroker.h (plugin -> broker).
//
// A bridge knows nothing about entities. It carries (endpoint, json, time) both ways:
//
//   in   the transport delivers a value on an endpoint -> brokerP->sampleIn() -> the broker finds the
//        endpoint's Channel and writes the value into the Channel's entity attribute
//   out  an attribute a Channel carries is written -> publish(endpoint, json) -> the transport sends it
//
// Which endpoint is which attribute is the broker's: the Channels, from the "ngsild" section of this
// bridge's member of the --bridgeConfig file. The plugin reads the rest of its member ("server").
//
// An endpoint is an OPC UA NodeId; what it carries - a value, or a model - is the node's class
// (opcuaTransport.h). The protocol is in opcuaTransport.c.
//
#include <stdbool.h>                                  // bool
#include <stdio.h>                                    // fopen, fread, fseek, ftell
#include <stdlib.h>                                   // malloc, free
#include <string.h>                                   // strdup, strcmp
#include <pthread.h>                                  // pthread_rwlock_*

#include "corLog/corLog.h"                            // COR_E, COR_W
#include "corAlloc/CorAlloc.h"                        // CorAlloc
#include "corAlloc/corAllocBufferInit.h"              // corAllocBufferInit
#include "corAlloc/corAllocBufferReset.h"             // corAllocBufferReset
#include "corJson/CorJson.h"                          // CorJson
#include "corJson/corJsonCreate.h"                    // corJsonCreate
#include "corJson/corJsonParse.h"                     // corJsonParse
#include "corTree/CorNode.h"                          // CorNode
#include "corTree/corTreeLookup.h"                    // corTreeLookup
#include "corTree/corTreeBuilder.h"                   // corTreeObject, corTreeString, corTreeInteger, corTreeChildAdd
#include "corJson/corJsonRender.h"                    // corJsonFastRender
#include "corJson/corJsonRenderSize.h"                // corJsonFastRenderSize

#include "corBridge/BridgeDriver.h"                   // BridgeDriver, BridgeChannelKind, BridgeDirection
#include "corBridge/BridgeBroker.h"                   // BridgeBroker, BRIDGE_*

#include "opcuaTransport.h"                            // opcuaTransport*



// -----------------------------------------------------------------------------
//
// The broker's side of the seam - kept from init() until close(); read by the transport's threads (atomic)
//
static const BridgeBroker* brokerP = NULL;



// -----------------------------------------------------------------------------
//
// The Bridges: the plugin's own (alias "opcua", from the --bridgeConfig file - NULL: the file names no server)
// and those made over the broker's API (bridgeAdd, bridge ABI 17), each its own connection
//
// A Bridge made over the API is an OpcuaBridge - the handle the broker keeps. A PATCH (bridgeUpdate) swaps its
// connection. The broker lets no call into the instance through while it does (BridgeInstance's callLock), but a
// Service Execution finds its Bridge by its URL, not through the broker's instance: bridgeLock - held shared while
// a Call is queued, exclusive while a Bridge's connection is swapped or the Bridge removed.
//
typedef struct OpcuaBridge
{
  char*                alias;
  OpcuaConn*           connP;
  struct OpcuaBridge*  next;
} OpcuaBridge;

static OpcuaConn*        fileConn   = NULL;
static OpcuaBridge*      bridgeList = NULL;
static pthread_rwlock_t  bridgeLock = PTHREAD_RWLOCK_INITIALIZER;



// -----------------------------------------------------------------------------
//
// opcuaReceive - the transport delivered a value: hand it to the broker
//
// On the transport's thread. The broker sets up its own per-request state inside sampleIn and takes
// its own locks - the plugin prepares nothing. bridgeName is the Bridge's alias ("opcua" for the plugin's own):
// the broker finds the Channel by (alias, endpoint).
//
// BRIDGE_NOT_FOUND is not an error: nothing claims the endpoint. BRIDGE_BAD_INPUT is a payload that is
// not JSON - the broker has logged it and dropped the value.
//
// ⚠ json is a copy the transport made for this call and frees after it - never a string literal, and
// never a buffer it reads again: coraine up to 0.4.0 parses the text IN PLACE, although the contract
// says the plugin's text is left alone.
//
static void opcuaReceive(const char* bridgeName, const char* endpoint, const char* json, int64_t timeNs)
{
  const BridgeBroker* bP = __atomic_load_n(&brokerP, __ATOMIC_ACQUIRE);

  if (bP == NULL)
    return;

  int r = bP->sampleIn(bridgeName, endpoint, json, timeNs);

  if ((r != BRIDGE_OK) && (r != BRIDGE_NOT_FOUND))
    COR_W("opcua '%s': the value on '%s' was not taken (%d)", bridgeName, endpoint, r);
}



// -----------------------------------------------------------------------------
//
// opcuaStatus - the transport says whether an endpoint can be carried, and why not: GET /ngsi-ld/ex/v1/channels
// (or /assetChannels) shows it - the server cannot be reached, has no such node, is back
//
static void opcuaStatus(const char* bridgeName, const char* endpoint, bool available, const char* reason)
{
#if BRIDGE_ABI_VERSION >= 12
  const BridgeBroker* bP = __atomic_load_n(&brokerP, __ATOMIC_ACQUIRE);

  if ((bP != NULL) && (bP->abiVersion >= 12) && (bP->channelStatusIn != NULL))
    bP->channelStatusIn(bridgeName, endpoint, (available == true) ? BridgeChannelAvailable : BridgeChannelDormant, reason);
#else
  (void) bridgeName;
  (void) endpoint;
  (void) available;
  (void) reason;
#endif
}



#if BRIDGE_ABI_VERSION >= 11
// -----------------------------------------------------------------------------
//
// opcuaCallEnded - a method's Call has ended: the Service Execution completed (the output arguments by name)
// or failed (why, in a ProblemDetails). On the transport's thread
//
static void opcuaCallEnded(const char* bridgeName, const char* executionId, bool ok, const char* outputJson, const char* why)
{
  const BridgeBroker* bP = __atomic_load_n(&brokerP, __ATOMIC_ACQUIRE);

  if ((bP == NULL) || (bP->abiVersion < 11) || (bP->serviceUpdateIn == NULL))
    return;

  int r;

  if (ok == true)
    r = bP->serviceUpdateIn(bridgeName, executionId, "completed", NULL, outputJson, NULL);
  else
  {
    CorAlloc ka;
    char     kaBuf[4096];
    char     pd[2048];

    corAllocBufferInit(&ka, kaBuf, sizeof(kaBuf), 4096, NULL, "opcua problem");

    CorNode* pdP = corTreeObject(&ka, NULL);

    corTreeChildAdd(pdP, corTreeString(&ka, "type",   "https://uri.etsi.org/ngsi-ld/errors/InternalError"));
    corTreeChildAdd(pdP, corTreeString(&ka, "title",  "The OPC UA method call failed"));
    corTreeChildAdd(pdP, corTreeInteger(&ka, "status", 502));
    corTreeChildAdd(pdP, corTreeString(&ka, "detail", (char*) why));

    bool fits = (corJsonFastRenderSize(pdP) < (int) sizeof(pd));

    if (fits == true)
      corJsonFastRender(pdP, pd);

    r = bP->serviceUpdateIn(bridgeName, executionId, "failed", NULL, NULL, (fits == true) ? pd : NULL);
    corAllocBufferReset(&ka, false);
  }

  if ((r != BRIDGE_OK) && (r != BRIDGE_NOT_FOUND))
    COR_W("opcua '%s': the broker did not take the end of execution '%s' (%d)", bridgeName, executionId, r);
}



// -----------------------------------------------------------------------------
//
// opcuaServiceExecute - BridgeDriver.serviceExecute, ABI 11: a Service Registration's endpoint
// opcua://<object NodeId>/<method NodeId> - the method called on the object, the execution input its
// input arguments by name. On a broker thread: queued, the outcome reported later (opcuaCallEnded)
//
// opcua://<alias>/<object NodeId>/<method NodeId> is a method of the server of Bridge <alias> - one made over the
// broker's API: its models' operations are named so
//
static int opcuaServiceExecute(const char* url, const char* executionId, const char* inputJson)
{
  char alias[128];
  char rest[2048];
  int  r = BRIDGE_NOT_FOUND;

  pthread_rwlock_rdlock(&bridgeLock);

  if (opcuaTransportBridgeOf(url, alias, sizeof(alias), rest, sizeof(rest)) == true)
  {
    for (OpcuaBridge* obP = bridgeList; obP != NULL; obP = obP->next)
    {
      if (strcmp(obP->alias, alias) == 0)
      {
        r = opcuaTransportCall(obP->connP, rest, executionId, inputJson);
        break;
      }
    }
  }
  else if (fileConn != NULL)
    r = opcuaTransportCall(fileConn, url, executionId, inputJson);

  pthread_rwlock_unlock(&bridgeLock);
  return r;
}



// -----------------------------------------------------------------------------
//
// opcuaServiceCancel - BridgeDriver.serviceCancel, ABI 11: an OPC UA Call cannot be taken back
//
static int opcuaServiceCancel(const char* url, const char* executionId)
{
  (void) url;
  (void) executionId;

  return BRIDGE_UNSUPPORTED;
}
#endif



// -----------------------------------------------------------------------------
//
// configLoad - the whole --bridgeConfig file, NUL-terminated; malloc'd. NULL: not readable
//
// All of it: the file holds every bridge's Channels, and the broker takes up to 4 MiB.
//
static char* configLoad(const char* path)
{
  FILE* fP = fopen(path, "r");
  if (fP == NULL)
    return NULL;

  char* text = NULL;
  long  size = (fseek(fP, 0, SEEK_END) == 0) ? ftell(fP) : -1;

  if ((size >= 0) && (fseek(fP, 0, SEEK_SET) == 0) && ((text = malloc(size + 1)) != NULL))
  {
    if (fread(text, 1, size, fP) == (size_t) size)
      text[size] = 0;
    else
    {
      free(text);
      text = NULL;
    }
  }

  fclose(fP);
  return text;
}



// -----------------------------------------------------------------------------
//
// opcuaInit - bring the transport up
//
// The --bridgeConfig file is one JSON object, one member per bridge alias. The broker reads every
// member's "ngsild" section (the Channels); the rest of the member is the plugin's:
//
//   { "opcua": { "server": { ... }, "ngsild": { "topics": { "<endpoint>": { "entityId": ..., ... } } } } }
//
// Called once, late in the broker's startup: the store and the Channels are up, so a value arriving on
// the first callback has somewhere to land. The broker adds the Channels (channelAddInfo) after this.
//
static int opcuaInit(const char* configFile, const BridgeBroker* _brokerP)
{
  CorAlloc  ka;
  CorJson   cj;
  char      buf[16 * 1024];
  CorNode*  serverP = NULL;
  char*     text    = (configFile != NULL) ? configLoad(configFile) : NULL;

  brokerP = _brokerP;

  corAllocBufferInit(&ka, buf, sizeof(buf), 16 * 1024, NULL, "opcua config");
  corJsonCreate(&cj, &ka);

  if (text != NULL)
  {
    CorNode* rootP   = corJsonParse(&cj, text);       // valid JSON: the broker has parsed the same file
    CorNode* bridgeP = (rootP != NULL) ? corTreeLookup(rootP, "opcua") : NULL;

    serverP = (bridgeP != NULL) ? corTreeLookup(bridgeP, "server") : NULL;
  }

  //
  // "server": { "url": "opc.tcp://<host>:<port>", "publishingIntervalMs": 500, "samplingIntervalMs": 250 } -
  // the client connects on its own thread: a server that is not up yet makes the endpoints dormant, it
  // does not hold the broker's startup
  //
#if BRIDGE_ABI_VERSION >= 11
  opcuaTransportCallFunc(opcuaCallEnded);
#endif

  //
  // No "server": no connection of the plugin's own - its Bridges are made over the broker's API (bridgeAdd), and
  // a Channel of the file naming "opcua" is refused, saying so
  //
  int r = BRIDGE_OK;

  if (serverP != NULL)
  {
    char why[512];

    fileConn = opcuaTransportOpen("opcua", true, serverP, opcuaReceive, opcuaStatus, why, sizeof(why));

    if (fileConn == NULL)
    {
      COR_E("opcua: %s", why);
      r = BRIDGE_ERR;
    }
  }
  else
    COR_V("opcua: no \"server\" in the bridge configuration - only Bridges made over the API carry Channels");

  corAllocBufferReset(&ka, false);                    // nothing parsed here is kept
  free(text);                                         // after the tree: its strings point into it
  return r;
}



// -----------------------------------------------------------------------------
//
// opcuaClose - must not return until no thread of the plugin can call sampleIn
//
// The broker is let go of FIRST: what the connections' threads would still tell it - a Call ended because its
// connection is closing - is not for a broker shutting down. The broker has brought every Bridge made over its API
// down already (bridgeDel); any left are closed here
//
static void opcuaClose(void)
{
  __atomic_store_n(&brokerP, NULL, __ATOMIC_RELEASE);

  opcuaTransportClose(fileConn);
  fileConn = NULL;

  pthread_rwlock_wrlock(&bridgeLock);
  OpcuaBridge* listP = bridgeList;
  bridgeList = NULL;
  pthread_rwlock_unlock(&bridgeLock);

  while (listP != NULL)
  {
    OpcuaBridge* nextP = listP->next;

    opcuaTransportClose(listP->connP);
    free(listP->alias);
    free(listP);
    listP = nextP;
  }
}



// -----------------------------------------------------------------------------
//
// channelInfoNone - this bridge takes no channelInfo keys yet: any is refused (*whyP)
//
// channelInfo is how to read or carry an endpoint - JSON text, an array of {"key": "...", "value": "..."},
// or NULL. The broker checks that shape and never a key: a key the plugin does not know is the plugin's to
// refuse. An empty array is no key.
//
static bool channelInfoNone(const char* info, const char** whyP)
{
  if (info == NULL)
    return true;

  const char* p = info;

  while ((*p == ' ') || (*p == '\n') || (*p == '\t'))
    p++;

  if ((p[0] == '[') && (strchr(p + 1, '{') == NULL))
    return true;

  *whyP = "this bridge takes no channelInfo keys";
  return false;
}



// -----------------------------------------------------------------------------
//
// channelRefused - say on the Channel why it is not carried: GET /ngsi-ld/ex/v1/channels shows it
//
// channelStatusIn (ABI 12) - from inside channelAddInfo, before it refuses, or at any time later from a
// thread of the plugin's own: a peer that turns out not to have the endpoint, one that cannot be
// reached (BridgeChannelDormant), one that is back (BridgeChannelAvailable). Built against corBridge
// headers from before ABI 12, or loaded by a broker without it, the reason is in the log only and the
// Channel shows the broker's own words.
//
static void channelRefused(const char* bridgeName, const char* endpoint, const char* why)
{
#if BRIDGE_ABI_VERSION >= 12
  const BridgeBroker* bP = __atomic_load_n(&brokerP, __ATOMIC_ACQUIRE);

  if ((bP != NULL) && (bP->abiVersion >= 12) && (bP->channelStatusIn != NULL))
    bP->channelStatusIn(bridgeName, endpoint, BridgeChannelDormant, why);
#else
  (void) bridgeName;
  (void) endpoint;
  (void) why;
#endif
}



// -----------------------------------------------------------------------------
//
// connChannelAdd - a Bridge starts carrying an endpoint
//
// Once per Channel. For BridgeDirectionIn or Both the plugin subscribes and calls sampleIn from then on; for Out,
// publish() must work. Topics only here: a service or an action is BRIDGE_UNSUPPORTED, and the broker marks such a
// Channel dormant - as it does on BRIDGE_BAD_INPUT, with the reason in GET /ngsi-ld/ex/v1/channels.
//
static int connChannelAdd(OpcuaConn* cnP, const char* bridgeName, const char* endpoint, BridgeChannelKind kind, BridgeDirection direction, const char* info)
{
  const char* why = NULL;

  if (kind != BridgeChannelTopic)
    why = "this bridge carries topics only (a Variable's value, an Object's model)";
  else if (cnP == NULL)
    why = "this Bridge has no server - set opcua.server.url in the bridge configuration";
  else if (channelInfoNone(info, &why) == true)
  {
    int r = opcuaTransportEndpointAdd(cnP, endpoint, direction, &why);

    if (r == BRIDGE_OK)
      return BRIDGE_OK;

    if (why == NULL)
      why = "the transport would not carry it";

    COR_E("opcua '%s': '%s': %s", bridgeName, endpoint, why);
    channelRefused(bridgeName, endpoint, why);
    return r;
  }

  COR_E("opcua '%s': '%s': %s", bridgeName, endpoint, why);
  channelRefused(bridgeName, endpoint, why);
  return (kind != BridgeChannelTopic) ? BRIDGE_UNSUPPORTED : BRIDGE_BAD_INPUT;
}



// -----------------------------------------------------------------------------
//
// The plugin's own Bridge's slots - the file's
//
static int opcuaChannelAddInfo(const char* endpoint, BridgeChannelKind kind, BridgeDirection direction, const char* info)
{
  return connChannelAdd(fileConn, "opcua", endpoint, kind, direction, info);
}

static int opcuaChannelAdd(const char* endpoint, BridgeChannelKind kind, BridgeDirection direction)   // a host before ABI 9
{
  return connChannelAdd(fileConn, "opcua", endpoint, kind, direction, NULL);
}

static int opcuaChannelDel(const char* endpoint)
{
  return (fileConn != NULL) ? opcuaTransportEndpointDel(fileConn, endpoint) : BRIDGE_NOT_FOUND;
}

//
// opcuaPublish - on a BROKER thread, inside the request that wrote the attribute: hand the value to the transport
// and return. json is borrowed. A value that arrived through sampleIn is never published back out: the broker sees
// to that
//
static int opcuaPublish(const char* endpoint, const char* json)
{
  return (fileConn != NULL) ? opcuaTransportSend(fileConn, endpoint, json) : BRIDGE_NOT_FOUND;
}

#if BRIDGE_ABI_VERSION >= 14
static int opcuaInventory(const char* from, int depth, int timeoutMs, char** jsonP, char* errBuf, int errBufLen)
{
  if (fileConn == NULL)
  {
    snprintf(errBuf, errBufLen, "this Bridge has no server");
    return BRIDGE_ERR;
  }

  return opcuaTransportInventory(fileConn, from, depth, timeoutMs, jsonP, errBuf, errBufLen);
}
#endif



#if BRIDGE_ABI_VERSION >= 17
// -----------------------------------------------------------------------------
//
// optionsConn - a Bridge's bridgeOptions (bridgeAdd, bridgeUpdate) is the file's "opcua" member without its
// "ngsild": { "server": { "url", "security", "user", ... } }. The connection made from it; NULL with why
//
static OpcuaConn* optionsConn(const char* alias, const char* configJson, char* errBuf, int errBufLen)
{
  char* text = strdup(configJson);

  if (text == NULL)
  {
    snprintf(errBuf, errBufLen, "out of memory");
    return NULL;
  }

  CorAlloc   ka;
  CorJson    cj;
  char       buf[16 * 1024];
  OpcuaConn* cnP = NULL;

  corAllocBufferInit(&ka, buf, sizeof(buf), 16 * 1024, NULL, "opcua bridgeOptions");
  corJsonCreate(&cj, &ka);

  CorNode* rootP   = corJsonParse(&cj, text);
  CorNode* serverP = ((rootP != NULL) && (rootP->type == CorObject)) ? corTreeLookup(rootP, "server") : NULL;

  if ((serverP == NULL) || (serverP->type != CorObject))
    snprintf(errBuf, errBufLen, "bridgeOptions.server is missing - { \"server\": { \"url\": \"opc.tcp://<host>:<port>\" } }");
  else
    cnP = opcuaTransportOpen(alias, false, serverP, opcuaReceive, opcuaStatus, errBuf, errBufLen);

  corAllocBufferReset(&ka, false);
  free(text);
  return cnP;
}



// -----------------------------------------------------------------------------
//
// opcuaBridgeAdd - a Bridge made over the broker's API: its own connection, to the server of its bridgeOptions
//
static int opcuaBridgeAdd(const char* alias, const char* configJson, void** instancePP, char* errBuf, int errBufLen)
{
  OpcuaBridge* obP = (OpcuaBridge*) calloc(1, sizeof(OpcuaBridge));

  if ((obP == NULL) || ((obP->alias = strdup(alias)) == NULL))
  {
    free(obP);
    snprintf(errBuf, errBufLen, "out of memory");
    return BRIDGE_ERR;
  }

  obP->connP = optionsConn(alias, configJson, errBuf, errBufLen);

  if (obP->connP == NULL)
  {
    free(obP->alias);
    free(obP);
    return BRIDGE_BAD_INPUT;
  }

  pthread_rwlock_wrlock(&bridgeLock);
  obP->next  = bridgeList;
  bridgeList = obP;
  pthread_rwlock_unlock(&bridgeLock);

  *instancePP = obP;
  return BRIDGE_OK;
}



// -----------------------------------------------------------------------------
//
// opcuaBridgeUpdate - a new connection from the new bridgeOptions, made first: options that cannot be used leave
// the Bridge as it was. Then swapped in, and the old one closed - with its endpoints: the broker hands the Bridge's
// Channels over again
//
static int opcuaBridgeUpdate(void* instanceP, const char* configJson, char* errBuf, int errBufLen)
{
  OpcuaBridge* obP   = (OpcuaBridge*) instanceP;
  OpcuaConn*   connP = optionsConn(obP->alias, configJson, errBuf, errBufLen);

  if (connP == NULL)
    return BRIDGE_BAD_INPUT;

  pthread_rwlock_wrlock(&bridgeLock);
  OpcuaConn* oldP = obP->connP;
  obP->connP = connP;
  pthread_rwlock_unlock(&bridgeLock);

  opcuaTransportClose(oldP);
  return BRIDGE_OK;
}



// -----------------------------------------------------------------------------
//
// opcuaBridgeDel - the Bridge's connection closed and the Bridge gone
//
static void opcuaBridgeDel(void* instanceP)
{
  OpcuaBridge* obP = (OpcuaBridge*) instanceP;

  pthread_rwlock_wrlock(&bridgeLock);
  for (OpcuaBridge** prevPP = &bridgeList; *prevPP != NULL; prevPP = &(*prevPP)->next)
  {
    if (*prevPP == obP)
    {
      *prevPP = obP->next;
      break;
    }
  }
  pthread_rwlock_unlock(&bridgeLock);

  opcuaTransportClose(obP->connP);
  free(obP->alias);
  free(obP);
}



// -----------------------------------------------------------------------------
//
// A Bridge's slots - as the plugin's own Bridge's, on its connection
//
static int opcuaInstChannelAdd(void* instanceP, const char* endpoint, BridgeChannelType type, BridgeChannelKind kind, BridgeDirection direction, const char* info)
{
  OpcuaBridge* obP = (OpcuaBridge*) instanceP;

  (void) type;
  return connChannelAdd(obP->connP, obP->alias, endpoint, kind, direction, info);
}

static int opcuaInstChannelDel(void* instanceP, const char* endpoint)
{
  return opcuaTransportEndpointDel(((OpcuaBridge*) instanceP)->connP, endpoint);
}

static int opcuaInstPublish(void* instanceP, const char* endpoint, const char* json)
{
  return opcuaTransportSend(((OpcuaBridge*) instanceP)->connP, endpoint, json);
}

static int opcuaInstInventory(void* instanceP, const char* from, int depth, int timeoutMs, char** jsonP, char* errBuf, int errBufLen)
{
  return opcuaTransportInventory(((OpcuaBridge*) instanceP)->connP, from, depth, timeoutMs, jsonP, errBuf, errBufLen);
}
#endif



// -----------------------------------------------------------------------------
//
// opcuaVersionInfo - one line for GET /version: the plugin, and what it links
//
static const char* opcuaVersionInfo(void)
{
  static char line[96];

  snprintf(line, sizeof(line), "opcua 0.1.0 (%s)", opcuaTransportVersion());
  return line;
}



// -----------------------------------------------------------------------------
//
// bridgeRegister - the one symbol the broker looks for, and the one this .so exports
//
// Everything else is hidden (-fvisibility=hidden in the makefile). A plugin written in C++ declares
// it extern "C", or the broker's dlsym does not find it.
//
// The broker zeroes the struct, writes ITS BRIDGE_ABI_VERSION into abiVersion, and calls this. The struct
// is the broker's, allocated at the size of ITS header: a slot newer than the broker is not there, so a
// slot is filled only when the broker's abiVersion has it. A slot left NULL means "not supported".
// abiVersion is then overwritten with this plugin's - the broker logs a mismatch and shows it in
// GET /version.
//
// Not filled here, all optional: args (command-line options of the plugin's own), the service and
// action entry points (ABI 2-4), notifySchemes + notify (ABI 10, notifications to a URI scheme of the
// transport - corMqttBridge). See BridgeDriver.h.
//
__attribute__((visibility("default"))) void bridgeRegister(BridgeDriver* driverP)
{
  if (driverP->abiVersion < 1)
    driverP->abiVersion = 1;                          // a host from before the handshake

  driverP->alias       = "opcua";                      // --bridges opcua, and its member of --bridgeConfig
  driverP->version     = "0.1.0";
  driverP->args        = NULL;
  driverP->init        = opcuaInit;
  driverP->close       = opcuaClose;
  driverP->versionInfo = opcuaVersionInfo;
  driverP->channelAdd  = opcuaChannelAdd;
  driverP->channelDel  = opcuaChannelDel;
  driverP->publish     = opcuaPublish;

  if (driverP->abiVersion >= 9)
    driverP->channelAddInfo = opcuaChannelAddInfo;

#if BRIDGE_ABI_VERSION >= 11
  if (driverP->abiVersion >= 11)
  {
    driverP->serviceSchemes = "opcua";                // opcua://<object NodeId>/<method NodeId> - a method, called
    driverP->serviceExecute = opcuaServiceExecute;
    driverP->serviceCancel  = opcuaServiceCancel;
  }
#endif

#if BRIDGE_ABI_VERSION >= 14
  if (driverP->abiVersion >= 14)
    driverP->inventory = opcuaInventory;              // for a mapping tool: the address space
#endif

#if BRIDGE_ABI_VERSION >= 17
  //
  // ABI 17 - more Bridges than the file's: one connection each, to the server of their bridgeOptions
  //
  if (driverP->abiVersion >= 17)
  {
    driverP->bridgeAdd      = opcuaBridgeAdd;
    driverP->bridgeUpdate   = opcuaBridgeUpdate;
    driverP->bridgeDel      = opcuaBridgeDel;
    driverP->instChannelAdd = opcuaInstChannelAdd;
    driverP->instChannelDel = opcuaInstChannelDel;
    driverP->instPublish    = opcuaInstPublish;
    driverP->instInventory  = opcuaInstInventory;
  }
#endif

  driverP->abiVersion  = BRIDGE_ABI_VERSION;
}
