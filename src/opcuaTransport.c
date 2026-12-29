//
// FILE            opcuaTransport.c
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
// OPC UA, through open62541's client - see opcuaTransport.h.
//
// One thread (clientThread) owns the UA_Client: every call into open62541 is made on it. The broker's calls
// - an endpoint added, a value written - are put in a queue the thread empties between iterations of the
// client. Nothing a broker thread does waits on the server.
//
#include <ctype.h>                                    // isalnum, isxdigit
#include <errno.h>                                    // errno
#include <math.h>                                     // isfinite
#include <pthread.h>                                  // pthread_*
#include <stdarg.h>                                   // va_list
#include <stdio.h>                                    // snprintf, vsnprintf
#include <stdlib.h>                                   // malloc, realloc, free, strtod
#include <string.h>                                   // strlen, strcmp, strdup, memcpy
#include <time.h>                                     // nanosleep
#include <unistd.h>                                   // usleep

#include <open62541/client.h>
#include <open62541/client_config_default.h>
#include <open62541/client_highlevel.h>
#include <open62541/client_highlevel_async.h>
#include <open62541/client_subscriptions.h>
#include <open62541/plugin/log.h>

#include "corLog/corLog.h"                            // COR_E, COR_W, COR_V, COR_T
#include "corAlloc/CorAlloc.h"                        // CorAlloc
#include "corAlloc/corAllocBufferInit.h"              // corAllocBufferInit
#include "corAlloc/corAllocBufferReset.h"             // corAllocBufferReset
#include "corJson/CorJson.h"                          // CorJson
#include "corJson/corJsonCreate.h"                    // corJsonCreate
#include "corJson/corJsonParse.h"                     // corJsonParse
#include "corJson/corJsonRender.h"                    // corJsonFastRender
#include "corJson/corJsonRenderSize.h"                // corJsonFastRenderSize
#include "corTree/CorNode.h"                          // CorNode
#include "corTree/corTreeLookup.h"                    // corTreeLookup
#include "corBridge/BridgeBroker.h"                   // BRIDGE_*

#include "opcuaSecurity.h"                            // opcuaSecurityConfigure
#include "opcuaTransport.h"                           // Own interface



// -----------------------------------------------------------------------------
//
// Buf - a growing JSON text
//
typedef struct Buf
{
  char*   s;
  size_t  len;
  size_t  size;
  bool    failed;
} Buf;

static void bufAdd(Buf* bP, const char* s, size_t n)
{
  if (bP->failed == true)
    return;

  if (bP->len + n + 1 > bP->size)
  {
    size_t size = (bP->size == 0) ? 1024 : bP->size * 2;

    while (size < bP->len + n + 1)
      size *= 2;

    char* s2 = (char*) realloc(bP->s, size);

    if (s2 == NULL)
    {
      bP->failed = true;
      return;
    }

    bP->s    = s2;
    bP->size = size;
  }

  memcpy(&bP->s[bP->len], s, n);
  bP->len        += n;
  bP->s[bP->len]  = 0;
}

static void bufStr(Buf* bP, const char* s)
{
  bufAdd(bP, s, strlen(s));
}

static void bufPrintf(Buf* bP, const char* fmt, ...)
{
  char    tmp[128];
  va_list args;

  va_start(args, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, args);
  va_end(args);

  if ((n > 0) && (n < (int) sizeof(tmp)))
    bufAdd(bP, tmp, n);
}

//
// bufNumber - a number, with the fewest digits that are it: 230.1, not 230.10000610351562 - a Float has 6 to 9, a Double 15 to 17
//
static void bufNumber(Buf* bP, double d, bool single)
{
  char text[64];
  int  digits = (single == true) ? 6 : 15;
  int  max    = (single == true) ? 9 : 17;

  do
    snprintf(text, sizeof(text), "%.*g", digits++, d);
  while ((digits <= max) && ((single == true) ? (strtof(text, NULL) != (float) d) : (strtod(text, NULL) != d)));

  bufStr(bP, text);
}

//
// bufJsonString - a JSON string, escaped; 'n' bytes of 's' (UA_String is not NUL-terminated)
//
static void bufJsonString(Buf* bP, const char* s, size_t n)
{
  bufAdd(bP, "\"", 1);

  for (size_t ix = 0; ix < n; ix++)
  {
    unsigned char c = (unsigned char) s[ix];

    if      (c == '"')  bufAdd(bP, "\\\"", 2);
    else if (c == '\\') bufAdd(bP, "\\\\", 2);
    else if (c == '\n') bufAdd(bP, "\\n", 2);
    else if (c == '\r') bufAdd(bP, "\\r", 2);
    else if (c == '\t') bufAdd(bP, "\\t", 2);
    else if (c < 0x20)  bufPrintf(bP, "\\u%04x", c);
    else                bufAdd(bP, (const char*) &c, 1);
  }

  bufAdd(bP, "\"", 1);
}

static void bufUaString(Buf* bP, const UA_String* sP)
{
  bufJsonString(bP, (const char*) sP->data, sP->length);
}



// -----------------------------------------------------------------------------
//
// nodeIdText - a NodeId as OPC UA writes it ("ns=2;s=Press17"); malloc'd, NULL on failure
//
static char* nodeIdText(const UA_NodeId* idP)
{
  UA_String out = UA_STRING_NULL;

  if (UA_NodeId_print(idP, &out) != UA_STATUSCODE_GOOD)
    return NULL;

  char* text = (char*) malloc(out.length + 1);

  if (text != NULL)
  {
    memcpy(text, out.data, out.length);
    text[out.length] = 0;
  }

  UA_String_clear(&out);
  return text;
}



// -----------------------------------------------------------------------------
//
// isoTime - a UA_DateTime as ISO 8601, UTC, milliseconds; false: ISO 8601 has no such year (OPC UA's "no end": the largest there is)
//
static bool isoTime(UA_DateTime t, char* buf, size_t size)   // buf: 64 bytes
{
  UA_DateTimeStruct d = UA_DateTime_toStruct(t);

  if ((d.year < 1) || (d.year > 9999))
    return false;

  snprintf(buf, size, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", d.year, d.month, d.day, d.hour, d.min, d.sec, d.milliSec);
  return true;
}

//
// unixNs - a SourceTimestamp as nanoseconds since 1970; 0: there is none (0 is OPC UA's "no time"), or it is centuries away
//
static int64_t unixNs(UA_DateTime t)
{
  if (t <= 0)
    return 0;

  int64_t since = t - UA_DATETIME_UNIX_EPOCH;

  return ((since > INT64_MAX / 100) || (since < INT64_MIN / 100)) ? 0 : since * 100;
}



// -----------------------------------------------------------------------------
//
// scalarJson - one value of a builtin type as JSON; false: a type without a JSON form here
//
static bool scalarJson(Buf* bP, const UA_DataType* typeP, const void* p)
{
  switch (typeP->typeKind)
  {
  case UA_DATATYPEKIND_BOOLEAN:  bufStr(bP, (*(const UA_Boolean*) p) ? "true" : "false"); return true;
  case UA_DATATYPEKIND_SBYTE:    bufPrintf(bP, "%d",   *(const UA_SByte*)  p);  return true;
  case UA_DATATYPEKIND_BYTE:     bufPrintf(bP, "%u",   *(const UA_Byte*)   p);  return true;
  case UA_DATATYPEKIND_INT16:    bufPrintf(bP, "%d",   *(const UA_Int16*)  p);  return true;
  case UA_DATATYPEKIND_UINT16:   bufPrintf(bP, "%u",   *(const UA_UInt16*) p);  return true;
  case UA_DATATYPEKIND_INT32:    bufPrintf(bP, "%d",   *(const UA_Int32*)  p);  return true;
  case UA_DATATYPEKIND_UINT32:   bufPrintf(bP, "%u",   *(const UA_UInt32*) p);  return true;
  case UA_DATATYPEKIND_INT64:    bufPrintf(bP, "%lld", (long long) *(const UA_Int64*) p);            return true;
  case UA_DATATYPEKIND_UINT64:   bufPrintf(bP, "%llu", (unsigned long long) *(const UA_UInt64*) p);  return true;
  case UA_DATATYPEKIND_STATUSCODE: bufPrintf(bP, "%u", *(const UA_StatusCode*) p); return true;

  case UA_DATATYPEKIND_FLOAT:
  case UA_DATATYPEKIND_DOUBLE:
  {
    double d = (typeP->typeKind == UA_DATATYPEKIND_FLOAT) ? (double) *(const UA_Float*) p : *(const UA_Double*) p;

    if (isfinite(d) == 0)
      bufStr(bP, "null");
    else
      bufNumber(bP, d, typeP->typeKind == UA_DATATYPEKIND_FLOAT);
    return true;
  }

  case UA_DATATYPEKIND_STRING:         bufUaString(bP, (const UA_String*) p); return true;
  case UA_DATATYPEKIND_LOCALIZEDTEXT:  bufUaString(bP, &((const UA_LocalizedText*) p)->text); return true;
  case UA_DATATYPEKIND_QUALIFIEDNAME:  bufUaString(bP, &((const UA_QualifiedName*) p)->name); return true;

  case UA_DATATYPEKIND_DATETIME:
  {
    char iso[64];

    if (isoTime(*(const UA_DateTime*) p, iso, sizeof(iso)) == false)
      return false;

    bufJsonString(bP, iso, strlen(iso));
    return true;
  }

  case UA_DATATYPEKIND_NODEID:
  {
    char* text = nodeIdText((const UA_NodeId*) p);

    if (text == NULL)
      return false;

    bufJsonString(bP, text, strlen(text));
    free(text);
    return true;
  }

  default:
    return false;
  }
}



// -----------------------------------------------------------------------------
//
// variantJson - a Variant's value as JSON: a scalar, or an array of them; "null" for what has no JSON form
//
static void variantJson(Buf* bP, const UA_Variant* vP)
{
  if ((vP == NULL) || (vP->type == NULL) || (vP->data == NULL))
  {
    bufStr(bP, "null");
    return;
  }

  if (UA_Variant_isScalar(vP) == true)
  {
    size_t before = bP->len;

    if (scalarJson(bP, vP->type, vP->data) == false)
    {
      bP->len = before;
      bufStr(bP, "null");
    }
    return;
  }

  bufStr(bP, "[");

  for (size_t ix = 0; ix < vP->arrayLength; ix++)
  {
    if (ix > 0)
      bufStr(bP, ",");

    size_t before = bP->len;

    if (scalarJson(bP, vP->type, (const char*) vP->data + ix * vP->type->memSize) == false)
    {
      bP->len = before;
      bufStr(bP, "null");
    }
  }

  bufStr(bP, "]");
}



// -----------------------------------------------------------------------------
//
// Endpoint - one endpoint the broker asked for
//
typedef enum EndpointKind
{
  EndpointUnknown  = 0,                               // not read from the server yet
  EndpointVariable = 1,
  EndpointModel    = 2                                // an Object: a model
} EndpointKind;

typedef struct Endpoint
{
  char*               name;                           // as the broker gave it
  UA_NodeId           nodeId;
  EndpointKind        kind;
  bool                ready;                          // read, subscribed - under the client of this connection
  const UA_DataType*  dataType;                       // a Variable's: what a published value is converted to
  char*               lastWritten;                    // the JSON of the last value written: its echo is not a sample
  bool                refused;                        // the server has no such node, or it is no Variable/Object
  bool                unreachableTold;                  // the broker has been told why there is no connection. The client's thread's
  BridgeDirection     direction;                      // a model's: Both - its Variables are written to (write-back)
  bool                deleted;                        // the broker stopped carrying it: found no more, freed by the client's thread (OpDel)
  struct Endpoint*    next;
} Endpoint;



// -----------------------------------------------------------------------------
//
// ModelVar - a Variable of a model whose AssetChannel writes back: what a value published on it is converted
// to. Made by the client's thread as the model is browsed, looked up by a broker thread - under mutex
//
typedef struct ModelVar
{
  char*               nodeId;                         // as text - what the broker publishes on
  UA_NodeId           id;
  char*               endpoint;                       // the model's root
  const void*         ownerP;                         // its Endpoint - one deleted and added again is another
  const UA_DataType*  dataType;                       // NULL: not a type a value converts to
  bool                writable;                       // its AccessLevel has CurrentWrite
  char*               lastWritten;                    // the JSON of the last value written: its echo is not a sample
  struct ModelVar*    next;
} ModelVar;



// -----------------------------------------------------------------------------
//
// ItemContext - what a monitored item belongs to
//
typedef struct ItemContext
{
  char*   endpoint;                                   // the broker's endpoint: a Variable, or a model's root
  char*   nodeId;                                     // the monitored Variable, as text (a model's values name it)
  bool    model;                                      // a variable of a model: { "values": [ ... ] }
  char*   modelValue;                                 // of a model: the value the model was read with - the first notification, if it still is that, is skipped
  const void* ownerP;                                 // its Endpoint
  UA_UInt32   monitoredItemId;                        // on the server - deleted with its Endpoint (OpDel)
  struct ItemContext* next;
} ItemContext;



// -----------------------------------------------------------------------------
//
// Op - a broker call, queued for the client's thread
//
typedef enum OpType
{
  OpAdd       = 0,
  OpDel       = 1,
  OpWrite     = 2,
  OpInventory = 3,
  OpCall      = 4
} OpType;

//
// InventoryReq - an inventory asked for: the broker's thread waits on it, the client's thread fills it in.
// Whoever is last frees it - the asker may have stopped waiting (abandoned)
//
typedef struct InventoryReq
{
  char*           from;                               // a NodeId; NULL: the Objects folder
  int             depth;
  char*           json;                               // the answer (malloc)
  int             r;                                  // BRIDGE_*
  char            err[256];
  bool            done;
  bool            abandoned;
  pthread_cond_t  cond;
} InventoryReq;

typedef struct Op
{
  OpType      type;
  char*       endpoint;
  InventoryReq* invP;                                 // OpInventory
  Endpoint*   endpointP;                              // OpDel: the Endpoint deleted - out of the list, to be freed
  char*       executionId;                            // OpCall - endpoint the object, json the input
  UA_NodeId   objectId;                               // OpCall
  UA_NodeId   methodId;                               // OpCall
  UA_Variant  value;                                  // OpWrite
  char*       json;                                   // OpCall: the input
  struct Op*  next;
} Op;



// -----------------------------------------------------------------------------
//
// OpcuaConn - one Bridge's connection: its server, its client and thread, its endpoints. The plugin's own Bridge
// (the configuration file's) is one; a Bridge made over the broker's API (bridge ABI 17) another
//
struct OpcuaConn
{
  char*              alias;                           // the Bridge's name: its upcalls carry it
  char*              urlPrefix;                       // in its operations' opcua:// URLs: "" (the file's Bridge), "<alias>/"
  char*              serverUrl;
  double             publishingIntervalMs;
  double             samplingIntervalMs;
  OpcuaReceiveFunc   receiveFunc;
  OpcuaStatusFunc    statusFunc;

  pthread_t          clientThreadId;
  bool               clientThreadRunning;
  volatile bool      stopping;

  pthread_mutex_t    mutex;                           // endpoints and ops
  Endpoint*          endpoints;
  ModelVar*          modelVars;
  Op*                opsHead;
  Op*                opsTail;

  // The client's thread only
  UA_Client*         client;
  UA_UInt32          subscriptionId;
  ItemContext*       items;
  bool               connected;
  char               unreachableReason[256];
  struct NameCache*  nameCache;

  UA_Logger          logger;                          // its context: this connection
};

static OpcuaCallFunc  callFunc = NULL;               // one for every Bridge: it is told which



// -----------------------------------------------------------------------------
//
// uaLog - open62541's log lines into the broker's log: warnings and errors only
//
static void uaLog(void* context, UA_LogLevel level, UA_LogCategory category, const char* msg, va_list args)
{
  OpcuaConn* cnP = (OpcuaConn*) context;

  (void) category;

  if (level < UA_LOGLEVEL_WARNING)
    return;

  char line[512];

  vsnprintf(line, sizeof(line), msg, args);

  if (level >= UA_LOGLEVEL_ERROR)
    COR_E("opcua '%s': open62541: %s", cnP->alias, line);
  else
    COR_W("opcua '%s': open62541: %s", cnP->alias, line);
}



// -----------------------------------------------------------------------------
//
// endpointFind - under mutex
//
static Endpoint* endpointFind(OpcuaConn* cnP, const char* name)
{
  for (Endpoint* eP = cnP->endpoints; eP != NULL; eP = eP->next)
  {
    if ((eP->deleted == false) && (strcmp(eP->name, name) == 0))
      return eP;
  }

  return NULL;
}



// -----------------------------------------------------------------------------
//
// modelVarFind - under mutex
//
static ModelVar* modelVarFind(OpcuaConn* cnP, const char* nodeId)
{
  for (ModelVar* mvP = cnP->modelVars; mvP != NULL; mvP = mvP->next)
  {
    if (strcmp(mvP->nodeId, nodeId) == 0)
      return mvP;
  }

  return NULL;
}



// -----------------------------------------------------------------------------
//
// modelVarsDrop - the Variables of a model, its Endpoint (NULL: of every model) - under mutex
//
static void modelVarsDrop(OpcuaConn* cnP, const void* ownerP)
{
  ModelVar** prevPP = &cnP->modelVars;

  while (*prevPP != NULL)
  {
    ModelVar* mvP = *prevPP;

    if ((ownerP != NULL) && (mvP->ownerP != ownerP))
    {
      prevPP = &mvP->next;
      continue;
    }

    *prevPP = mvP->next;

    free(mvP->nodeId);
    free(mvP->endpoint);
    free(mvP->lastWritten);
    UA_NodeId_clear(&mvP->id);
    free(mvP);
  }
}



// -----------------------------------------------------------------------------
//
// endpointNext - the endpoint after 'eP' (NULL: the first) that is not deleted, for the client's thread to walk the list with no
// lock held while it sets one up: a broker's thread puts endpoints first in the list, and only the client's thread frees them
//
static Endpoint* endpointNext(OpcuaConn* cnP, Endpoint* eP)
{
  pthread_mutex_lock(&cnP->mutex);

  eP = (eP == NULL) ? cnP->endpoints : eP->next;
  while ((eP != NULL) && (eP->deleted == true))
    eP = eP->next;

  pthread_mutex_unlock(&cnP->mutex);
  return eP;
}



// -----------------------------------------------------------------------------
//
// connectedSet / isConnected - the client's thread says it, a broker's asks
//
static void connectedSet(OpcuaConn* cnP, bool connected)
{
  pthread_mutex_lock(&cnP->mutex);
  cnP->connected = connected;
  pthread_mutex_unlock(&cnP->mutex);
}

static bool isConnected(OpcuaConn* cnP)
{
  pthread_mutex_lock(&cnP->mutex);
  bool connected = cnP->connected;
  pthread_mutex_unlock(&cnP->mutex);

  return connected;
}



// -----------------------------------------------------------------------------
//
// opNew / opQueue / opFree - a broker call for the client's thread; opQueue under mutex
//
static Op* opNew(OpType type, const char* endpoint)
{
  Op* opP = (Op*) calloc(1, sizeof(Op));

  if (opP == NULL)
    return NULL;

  opP->type = type;
  UA_Variant_init(&opP->value);

  if ((endpoint != NULL) && ((opP->endpoint = strdup(endpoint)) == NULL))
  {
    free(opP);
    return NULL;
  }

  return opP;
}

static void opQueue(OpcuaConn* cnP, Op* opP)
{
  if (cnP->opsTail == NULL)
    cnP->opsHead = opP;
  else
    cnP->opsTail->next = opP;

  cnP->opsTail = opP;
}

static void opFree(Op* opP)
{
  free(opP->endpoint);
  free(opP->json);
  free(opP->executionId);
  UA_NodeId_clear(&opP->objectId);
  UA_NodeId_clear(&opP->methodId);
  UA_Variant_clear(&opP->value);
  free(opP);
}



// -----------------------------------------------------------------------------
//
// itemsClear - the monitored items' contexts (the items themselves die with the subscription)
//
static void itemsClear(OpcuaConn* cnP)
{
  while (cnP->items != NULL)
  {
    ItemContext* nextP = cnP->items->next;

    free(cnP->items->endpoint);
    free(cnP->items->nodeId);
    free(cnP->items->modelValue);
    free(cnP->items);

    cnP->items = nextP;
  }
}



// -----------------------------------------------------------------------------
//
// echoIs - whether a value the server reports is the one the bridge wrote last. Under mutex
//
// Whatever it reports, the write is over: one of the value the node had already is not reported at all, and the next time
// the node gets that value it is the server's own change
//
static bool echoIs(char** lastWrittenP, const char* json)
{
  bool echo = (*lastWrittenP != NULL) && (json != NULL) && (strcmp(*lastWrittenP, json) == 0);

  if (*lastWrittenP != NULL)
    free(*lastWrittenP);
  *lastWrittenP = NULL;

  return echo;
}



// -----------------------------------------------------------------------------
//
// dataChange - a monitored item's value changed (on the client's thread, inside UA_Client_run_iterate)
//
static void dataChange(UA_Client* clientP, UA_UInt32 subId, void* subContext, UA_UInt32 monId, void* monContext, UA_DataValue* valueP)
{
  OpcuaConn* cnP = (OpcuaConn*) UA_Client_getContext(clientP);

  (void) subId;
  (void) subContext;
  (void) monId;

  ItemContext* icP = (ItemContext*) monContext;

  if ((icP == NULL) || (valueP == NULL) || (valueP->hasValue == false) || (cnP->receiveFunc == NULL))
    return;

  Buf     b      = { NULL, 0, 0, false };
  int64_t timeNs = (valueP->hasSourceTimestamp == true) ? unixNs(valueP->sourceTimestamp) : 0;

  if (icP->model == true)
  {
    //
    // The first one is the value the model was read with - unless it has changed since. And the echo of a write-back:
    // the server reports the value the bridge just wrote - not a sample
    //
    Buf v = { NULL, 0, 0, false };

    variantJson(&v, &valueP->value);

    bool same = (icP->modelValue != NULL) && (v.s != NULL) && (strcmp(icP->modelValue, v.s) == 0);

    if (icP->modelValue != NULL)
      free(icP->modelValue);
    icP->modelValue = NULL;

    pthread_mutex_lock(&cnP->mutex);

    ModelVar* mvP  = modelVarFind(cnP, icP->nodeId);
    bool      echo = (same == false) && (mvP != NULL) && (echoIs(&mvP->lastWritten, v.s) == true);   // 'same': the echo is yet to come

    pthread_mutex_unlock(&cnP->mutex);
    free(v.s);

    if ((same == true) || (echo == true))
      return;

    char iso[64] = "";

    if ((valueP->hasSourceTimestamp == true) && (isoTime(valueP->sourceTimestamp, iso, sizeof(iso)) == false))
      iso[0] = 0;

    bufStr(&b, "{\"values\":[{\"id\":");
    bufJsonString(&b, icP->nodeId, strlen(icP->nodeId));
    bufStr(&b, ",\"value\":");
    variantJson(&b, &valueP->value);

    if (iso[0] != 0)
    {
      bufStr(&b, ",\"sourceTime\":");
      bufJsonString(&b, iso, strlen(iso));
    }

    bufStr(&b, "}]}");
  }
  else
  {
    variantJson(&b, &valueP->value);

    //
    // The echo of the bridge's own Write: the server reports the value it was just given. Not a sample -
    // the broker wrote it
    //
    pthread_mutex_lock(&cnP->mutex);

    Endpoint* eP   = endpointFind(cnP, icP->endpoint);
    bool      echo = (eP != NULL) && (echoIs(&eP->lastWritten, b.s) == true);

    pthread_mutex_unlock(&cnP->mutex);

    if (echo == true)
    {
      free(b.s);
      return;
    }
  }

  if ((b.failed == false) && (b.s != NULL))
    cnP->receiveFunc(cnP->alias, icP->endpoint, b.s, (icP->model == true) ? 0 : timeNs);
  else
    COR_E("opcua '%s': a value of '%s' lost - out of memory", cnP->alias, icP->nodeId);

  free(b.s);
}



// -----------------------------------------------------------------------------
//
// monitor - a monitored item on a Variable, for an endpoint; the value the model was read with is taken over. Why not, when not
//
static UA_StatusCode monitor(OpcuaConn* cnP, const UA_NodeId* nodeIdP, Endpoint* ownerP, const char* nodeId, bool model, char* modelValue)
{
  ItemContext* icP = (ItemContext*) calloc(1, sizeof(ItemContext));

  if (icP != NULL)
  {
    icP->endpoint = strdup(ownerP->name);
    icP->nodeId   = strdup(nodeId);
  }

  if ((icP == NULL) || (icP->endpoint == NULL) || (icP->nodeId == NULL))
  {
    COR_E("opcua '%s': no monitored item on '%s' - out of memory", cnP->alias, nodeId);

    if (icP != NULL)
    {
      if (icP->endpoint != NULL) free(icP->endpoint);
      if (icP->nodeId != NULL)   free(icP->nodeId);
      free(icP);
    }

    if (modelValue != NULL)
      free(modelValue);
    return UA_STATUSCODE_BADOUTOFMEMORY;
  }

  icP->ownerP     = ownerP;
  icP->model      = model;
  icP->modelValue = modelValue;
  icP->next       = cnP->items;
  cnP->items      = icP;

  UA_MonitoredItemCreateRequest request = UA_MonitoredItemCreateRequest_default(*nodeIdP);

  request.requestedParameters.samplingInterval = cnP->samplingIntervalMs;

  UA_MonitoredItemCreateResult result = UA_Client_MonitoredItems_createDataChange(cnP->client, cnP->subscriptionId, UA_TIMESTAMPSTORETURN_BOTH,
                                                                                    request, icP, dataChange, NULL);
  UA_StatusCode sc = result.statusCode;

  icP->monitoredItemId = result.monitoredItemId;

  if (sc != UA_STATUSCODE_GOOD)
    COR_W("opcua '%s': no monitored item on '%s' (%s)", cnP->alias, nodeId, UA_StatusCode_name(sc));

  UA_MonitoredItemCreateResult_clear(&result);
  return sc;
}



#define WALK_NODES_MAX  10000                         // a model larger than this is cut there, and says so
#define WALK_DEPTH_MAX  16



// -----------------------------------------------------------------------------
//
// browseAll - every reference of a node, forward; the caller clears. false: the server did not answer, nothing to clear
//
static bool browseAll(OpcuaConn* cnP, const UA_NodeId* nodeIdP, UA_BrowseResult* resultP)
{
  UA_BrowseRequest request;
  UA_BrowseRequest_init(&request);

  UA_BrowseDescription bd;
  UA_BrowseDescription_init(&bd);

  bd.nodeId          = *nodeIdP;
  bd.browseDirection = UA_BROWSEDIRECTION_FORWARD;
  bd.referenceTypeId = UA_NODEID_NUMERIC(0, UA_NS0ID_REFERENCES);
  bd.includeSubtypes = true;
  bd.nodeClassMask   = 0;                           // every class: a type definition is an ObjectType - the walk picks its children
  bd.resultMask      = UA_BROWSERESULTMASK_ALL;

  request.nodesToBrowse     = &bd;
  request.nodesToBrowseSize = 1;

  UA_BrowseResponse response = UA_Client_Service_browse(cnP->client, request);

  UA_BrowseResult_init(resultP);

  if ((response.responseHeader.serviceResult != UA_STATUSCODE_GOOD) || (response.resultsSize != 1))
  {
    UA_BrowseResponse_clear(&response);
    return false;
  }

  UA_BrowseResult_copy(&response.results[0], resultP);
  UA_BrowseResponse_clear(&response);

  //
  // A server that returns references a page at a time: the rest, one page after the other. All of them, or it is a failure:
  // a model without some of its nodes is another model
  //
  for (int page = 0; resultP->continuationPoint.length > 0; page++)
  {
    UA_BrowseNextRequest next;
    UA_BrowseNextRequest_init(&next);

    next.continuationPoints     = &resultP->continuationPoint;
    next.continuationPointsSize = 1;

    UA_BrowseNextResponse nextResponse = UA_Client_Service_browseNext(cnP->client, next);
    UA_BrowseResult*      pageP        = (nextResponse.resultsSize == 1) ? &nextResponse.results[0] : NULL;
    bool                  ok           = (nextResponse.responseHeader.serviceResult == UA_STATUSCODE_GOOD) && (pageP != NULL) && (pageP->statusCode == UA_STATUSCODE_GOOD) &&
                                         (page < WALK_NODES_MAX) && (cnP->stopping == false);       // a server that always has one more

    UA_ByteString_clear(&resultP->continuationPoint);

    //
    // A page may have nothing in it - its array is then no memory to free or to grow (UA_EMPTY_ARRAY_SENTINEL), as the first one's may be
    //
    if ((ok == true) && (pageP->referencesSize > 0))
    {
      size_t total = resultP->referencesSize + pageP->referencesSize;
      void*  refs  = UA_realloc((resultP->referencesSize > 0) ? resultP->references : NULL, total * sizeof(UA_ReferenceDescription));

      if (refs != NULL)
      {
        resultP->references = (UA_ReferenceDescription*) refs;
        memcpy(&resultP->references[resultP->referencesSize], pageP->references, pageP->referencesSize * sizeof(UA_ReferenceDescription));
        resultP->referencesSize = total;
        UA_free(pageP->references);                   // moved: the references' members now belong to resultP
        pageP->references     = NULL;
        pageP->referencesSize = 0;
      }
      else
        ok = false;
    }

    if (ok == true)
    {
      resultP->continuationPoint = pageP->continuationPoint;
      UA_ByteString_init(&pageP->continuationPoint);
    }

    UA_BrowseNextResponse_clear(&nextResponse);

    if (ok == false)
    {
      UA_BrowseResult_clear(resultP);
      return false;
    }
  }

  return true;
}



// -----------------------------------------------------------------------------
//
// browseName - a node's BrowseName, malloc'd text; NULL on failure. A small cache: type and reference-type
// names are asked for again and again
//
typedef struct NameCache
{
  UA_NodeId          id;
  char*              name;
  struct NameCache*  next;
} NameCache;


static const char* browseName(OpcuaConn* cnP, const UA_NodeId* idP)
{
  for (NameCache* cP = cnP->nameCache; cP != NULL; cP = cP->next)
  {
    if (UA_NodeId_equal(&cP->id, idP) == true)
      return cP->name;
  }

  UA_QualifiedName qn;
  UA_QualifiedName_init(&qn);

  if (UA_Client_readBrowseNameAttribute(cnP->client, *idP, &qn) != UA_STATUSCODE_GOOD)
    return NULL;

  NameCache* cP = (NameCache*) calloc(1, sizeof(NameCache));

  if (cP == NULL)
  {
    UA_QualifiedName_clear(&qn);
    return NULL;
  }

  cP->name = (char*) malloc(qn.name.length + 1);

  if (cP->name != NULL)
  {
    memcpy(cP->name, qn.name.data, qn.name.length);
    cP->name[qn.name.length] = 0;
  }

  UA_NodeId_copy(idP, &cP->id);
  cP->next  = cnP->nameCache;
  cnP->nameCache = cP;

  UA_QualifiedName_clear(&qn);
  return cP->name;
}

static void nameCacheClear(OpcuaConn* cnP)
{
  while (cnP->nameCache != NULL)
  {
    NameCache* nextP = cnP->nameCache->next;

    UA_NodeId_clear(&cnP->nameCache->id);
    free(cnP->nameCache->name);
    free(cnP->nameCache);

    cnP->nameCache = nextP;
  }
}



// -----------------------------------------------------------------------------
//
// unitCode - a Variable's EngineeringUnits as a UN/CEFACT common code ("BAR", "CEL"); false when it has none
//
// OPC UA encodes the common code in EUInformation.unitId: up to three characters, one per byte (Part 8,
// 5.6.3). A unitId that is no such code - a vendor's own numbering - is no unit here.
//
static bool unitCode(OpcuaConn* cnP, const UA_BrowseResult* refsP, char* code)
{
  for (size_t ix = 0; ix < refsP->referencesSize; ix++)
  {
    const UA_ReferenceDescription* rP = &refsP->references[ix];

    UA_String engineeringUnits = UA_STRING("EngineeringUnits");

    if ((rP->nodeClass != UA_NODECLASS_VARIABLE) || (UA_String_equal(&rP->browseName.name, &engineeringUnits) == false))
      continue;

    UA_Variant v;
    UA_Variant_init(&v);

    if ((UA_Client_readValueAttribute(cnP->client, rP->nodeId.nodeId, &v) != UA_STATUSCODE_GOOD) ||
        (UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_EUINFORMATION]) == false))
    {
      UA_Variant_clear(&v);
      return false;
    }

    UA_Int32 id = ((const UA_EUInformation*) v.data)->unitId;
    int      n  = 0;

    UA_Variant_clear(&v);

    if (id <= 0)
      return false;

    for (int shift = 24; shift >= 0; shift -= 8)
    {
      char c = (char) ((id >> shift) & 0xFF);

      if ((c == 0) && (n == 0))
        continue;

      if ((n == 3) || (((c < '0') || (c > '9')) && ((c < 'A') || (c > 'Z'))))
        return false;

      code[n++] = c;
    }

    code[n] = 0;
    return n > 0;
  }

  return false;
}



// -----------------------------------------------------------------------------
//
// Walk - one model being browsed
//
typedef struct Walk
{
  Buf          b;
  const char*  endpoint;
  UA_NodeId*   visitedV;                              // no node twice: OPC UA's graph has cycles
  int          visited;
  int          visitedMax;
  UA_NodeId*   variableV;                             // the Variables of the model - monitored once it is handed over
  const UA_DataType** typeV;                          // writeBack: each one's DataType (NULL: not one a value converts to)
  bool*        writableV;                             // writeBack: and whether it may be written
  char**       valueV;                                // each one's value in the model, as JSON (NULL: not kept - an inventory)
  int          variables;
  int          variablesMax;
  int          nodes;
  bool         failed;                                // the server did not answer, or no memory: what there is of the model is not all of it
  bool         inventory;                             // for a mapping tool: a Variable's dataType and writable, and no deeper than maxDepth
  bool         writeBack;                             // an AssetChannel that writes back: a Variable's DataType and AccessLevel read
  int          maxDepth;
} Walk;

static bool walkVisited(Walk* wP, const UA_NodeId* idP)
{
  for (int ix = 0; ix < wP->visited; ix++)
  {
    if (UA_NodeId_equal(&wP->visitedV[ix], idP) == true)
      return true;
  }

  if (wP->visited == wP->visitedMax)
  {
    int        max = (wP->visitedMax == 0) ? 256 : wP->visitedMax * 2;
    UA_NodeId* v   = (UA_NodeId*) realloc(wP->visitedV, max * sizeof(UA_NodeId));

    if (v == NULL)
    {
      wP->failed = true;
      return true;
    }

    wP->visitedV   = v;
    wP->visitedMax = max;
  }

  UA_NodeId_copy(idP, &wP->visitedV[wP->visited++]);
  return false;
}

static void walkVariable(Walk* wP, const UA_NodeId* idP, const UA_DataType* typeP, bool writable, char* value)
{
  if (wP->variables == wP->variablesMax)
  {
    int                 max = (wP->variablesMax == 0) ? 64 : wP->variablesMax * 2;
    UA_NodeId*          v   = (UA_NodeId*) realloc(wP->variableV, max * sizeof(UA_NodeId));
    const UA_DataType** t   = (v != NULL) ? (const UA_DataType**) realloc(wP->typeV, max * sizeof(UA_DataType*)) : NULL;
    bool*               w   = (t != NULL) ? (bool*) realloc(wP->writableV, max * sizeof(bool)) : NULL;
    char**              j   = (w != NULL) ? (char**) realloc(wP->valueV, max * sizeof(char*)) : NULL;

    if (v != NULL) wP->variableV = v;
    if (t != NULL) wP->typeV     = t;
    if (w != NULL) wP->writableV = w;

    if (j == NULL)
    {
      wP->failed = true;
      if (value != NULL)
        free(value);
      return;
    }

    wP->valueV       = j;
    wP->variablesMax = max;
  }

  wP->typeV[wP->variables]     = typeP;
  wP->writableV[wP->variables] = writable;
  wP->valueV[wP->variables]    = value;
  UA_NodeId_copy(idP, &wP->variableV[wP->variables++]);
}

static void walkFree(Walk* wP)
{
  for (int ix = 0; ix < wP->visited; ix++)
    UA_NodeId_clear(&wP->visitedV[ix]);

  for (int ix = 0; ix < wP->variables; ix++)
  {
    UA_NodeId_clear(&wP->variableV[ix]);
    if (wP->valueV[ix] != NULL)
      free(wP->valueV[ix]);
  }

  free(wP->visitedV);
  free(wP->variableV);
  free(wP->typeV);
  free(wP->writableV);
  free(wP->valueV);
  free(wP->b.s);
}



// -----------------------------------------------------------------------------
//
// isChildReference - a reference to what a node contains: HasComponent, HasOrderedComponent, HasProperty,
// Organizes. HasProperty of a Variable is metadata (EngineeringUnits, EURange) - read, not a child.
//
static bool isChildReference(const UA_NodeId* refTypeP)
{
  if (refTypeP->namespaceIndex != 0 || refTypeP->identifierType != UA_NODEIDTYPE_NUMERIC)
    return false;

  UA_UInt32 id = refTypeP->identifier.numeric;

  return (id == UA_NS0ID_HASCOMPONENT) || (id == UA_NS0ID_HASORDEREDCOMPONENT) || (id == UA_NS0ID_HASPROPERTY) || (id == UA_NS0ID_ORGANIZES);
}

//
// isTypeReference - references that say what a node is, not what it relates to: not mapped
//
static bool isTypeReference(const UA_NodeId* refTypeP)
{
  if (refTypeP->namespaceIndex != 0 || refTypeP->identifierType != UA_NODEIDTYPE_NUMERIC)
    return false;

  UA_UInt32 id = refTypeP->identifier.numeric;

  return (id == UA_NS0ID_HASTYPEDEFINITION) || (id == UA_NS0ID_HASMODELLINGRULE) || (id == UA_NS0ID_HASENCODING) ||
         (id == UA_NS0ID_HASSUBTYPE) || (id == UA_NS0ID_GENERATESEVENT) || (id == UA_NS0ID_HASDICTIONARYENTRY) ||
         (id == UA_NS0ID_HASINTERFACE) || (id == UA_NS0ID_HASADDIN);
}



// -----------------------------------------------------------------------------
//
// argumentIsArray - an argument the method takes an array for: a ValueRank of one or more dimensions (0 is
// OneOrMoreDimensions); Scalar (-1), Any (-2) and ScalarOrOneDimension (-3) take a scalar
//
static bool argumentIsArray(const UA_Argument* argP)
{
  return argP->valueRank >= 0;
}



// -----------------------------------------------------------------------------
//
// argumentXsType - an argument's DataType as an XML Schema type, the model's valueType; NULL: a DataType a
// call's input is not converted to (jsonToVariant)
//
static const char* argumentXsType(const UA_Argument* argP)
{
  const UA_DataType* typeP = UA_findDataType(&argP->dataType);

  if (typeP == NULL)
    return NULL;

  if (typeP == &UA_TYPES[UA_TYPES_BOOLEAN])  return "xs:boolean";
  if (typeP == &UA_TYPES[UA_TYPES_STRING])   return "xs:string";
  if (typeP == &UA_TYPES[UA_TYPES_SBYTE])    return "xs:byte";
  if (typeP == &UA_TYPES[UA_TYPES_BYTE])     return "xs:unsignedByte";
  if (typeP == &UA_TYPES[UA_TYPES_INT16])    return "xs:short";
  if (typeP == &UA_TYPES[UA_TYPES_UINT16])   return "xs:unsignedShort";
  if (typeP == &UA_TYPES[UA_TYPES_INT32])    return "xs:int";
  if (typeP == &UA_TYPES[UA_TYPES_UINT32])   return "xs:unsignedInt";
  if (typeP == &UA_TYPES[UA_TYPES_INT64])    return "xs:long";
  if (typeP == &UA_TYPES[UA_TYPES_UINT64])   return "xs:unsignedLong";
  if (typeP == &UA_TYPES[UA_TYPES_FLOAT])    return "xs:float";
  if (typeP == &UA_TYPES[UA_TYPES_DOUBLE])   return "xs:double";

  return NULL;
}



// -----------------------------------------------------------------------------
//
// bufArguments - a method's arguments as the model's variables: [{ "name", "valueType", "array" }] - valueType
// left out for a DataType the bridge does not convert; false: such an argument is there
//
static bool bufArguments(Buf* bP, const char* member, const UA_Variant* argsP)
{
  const UA_Argument* argV  = (const UA_Argument*) argsP->data;
  size_t             argN  = (argsP->type == &UA_TYPES[UA_TYPES_ARGUMENT]) ? argsP->arrayLength : 0;
  bool               allOk = true;

  bufPrintf(bP, ",\"%s\":[", member);

  for (size_t ix = 0; ix < argN; ix++)
  {
    const char* xsType = argumentXsType(&argV[ix]);

    bufStr(bP, (ix == 0) ? "{\"name\":" : ",{\"name\":");
    bufUaString(bP, &argV[ix].name);

    if (xsType != NULL)
    {
      bufStr(bP, ",\"valueType\":");
      bufJsonString(bP, xsType, strlen(xsType));
    }
    else
      allOk = false;

    if (argumentIsArray(&argV[ix]) == true)
      bufStr(bP, ",\"array\":true");

    bufStr(bP, "}");
  }

  bufStr(bP, "]");
  return allOk;
}



// -----------------------------------------------------------------------------
//
// bufUrlNodeId - a NodeId as an opcua:// URL has it: as OPC UA writes it, a '/', a '%' and what a URL does
// not take percent-encoded ("ns=2;s=P17.SetSpeed" as it is) - nodeIdDecode reads it back
//
static void bufUrlNodeId(Buf* bP, const char* text)
{
  for (const char* cP = text; *cP != 0; cP++)
  {
    unsigned char c = (unsigned char) *cP;

    if (isalnum(c) || (strchr("-._~;=:,", c) != NULL))
      bufAdd(bP, cP, 1);
    else
      bufPrintf(bP, "%%%02X", c);
  }
}



static bool methodArguments(OpcuaConn* cnP, const UA_NodeId* methodIdP, const char* which, UA_Variant* vP);   // below, with callRun



// -----------------------------------------------------------------------------
//
// walkMethod - a Method's arguments, and where the bridge calls it: opcua://<object NodeId>/<method NodeId>,
// the object the one it is in. No endpoint when the method is in no object (an inventory from the method), or
// an input argument has a DataType the bridge does not convert - a service that cannot run
//
static void walkMethod(OpcuaConn* cnP, Walk* wP, const UA_NodeId* idP, const char* idText, const UA_NodeId* objectIdP)
{
  Buf*       bP = &wP->b;
  UA_Variant inArgs;
  UA_Variant outArgs;

  if ((methodArguments(cnP, idP, "InputArguments", &inArgs) == false) || (methodArguments(cnP, idP, "OutputArguments", &outArgs) == false))
  {
    wP->failed = true;
    UA_Variant_clear(&inArgs);
    return;
  }

  bool  callable   = bufArguments(bP, "input", &inArgs);
  char* objectText = (objectIdP != NULL) ? nodeIdText(objectIdP) : NULL;

  bufArguments(bP, "output", &outArgs);

  if ((callable == true) && (objectText != NULL))
  {
    bufStr(bP, ",\"endpoint\":\"opcua://");
    bufStr(bP, cnP->urlPrefix);                       // a Bridge other than the plugin's own: its name
    bufUrlNodeId(bP, objectText);
    bufStr(bP, "/");
    bufUrlNodeId(bP, idText);
    bufStr(bP, "\"");
  }

  if (objectText != NULL)
    free(objectText);

  UA_Variant_clear(&inArgs);
  UA_Variant_clear(&outArgs);
}



// -----------------------------------------------------------------------------
//
// walkNode - one node, and what it contains, as the neutral node tree (coraine's AssetChannel.h); parentIdP the
// node it is in (NULL: the walk starts at it)
//
static void walkNode(OpcuaConn* cnP, Walk* wP, const UA_NodeId* idP, const UA_NodeId* parentIdP, UA_NodeClass nodeClass, const UA_QualifiedName* nameP, const UA_ExpandedNodeId* typeDefP, int depth)
{
  Buf* bP = &wP->b;

  wP->nodes++;

  char* idText = nodeIdText(idP);

  if (idText == NULL)
  {
    wP->failed = true;
    return;
  }

  //
  // The kind: an Object (a "folder" when its type is FolderType), a Variable, a Method
  //
  const char* kind = "object";

  if (nodeClass == UA_NODECLASS_VARIABLE)
    kind = "variable";
  else if (nodeClass == UA_NODECLASS_METHOD)
    kind = "method";
  else if ((typeDefP != NULL) && (typeDefP->nodeId.namespaceIndex == 0) && (typeDefP->nodeId.identifierType == UA_NODEIDTYPE_NUMERIC) &&
           (typeDefP->nodeId.identifier.numeric == UA_NS0ID_FOLDERTYPE))
    kind = "folder";

  bufStr(bP, "{\"node\":");
  bufJsonString(bP, kind, strlen(kind));

  bufStr(bP, ",\"id\":");
  bufJsonString(bP, idText, strlen(idText));
  bufStr(bP, ",\"name\":");
  bufUaString(bP, &nameP->name);

  if ((typeDefP != NULL) && (UA_NodeId_isNull(&typeDefP->nodeId) == false) && (nodeClass != UA_NODECLASS_METHOD))
  {
    char*       typeText = nodeIdText(&typeDefP->nodeId);
    const char* typeName = browseName(cnP, &typeDefP->nodeId);

    if (typeName != NULL)
    {
      bufStr(bP, ",\"typeName\":");
      bufJsonString(bP, typeName, strlen(typeName));
    }

    if (typeText != NULL)
    {
      bufStr(bP, ",\"typeDefinition\":");
      bufJsonString(bP, typeText, strlen(typeText));
      free(typeText);
    }
  }

  UA_BrowseResult refs;
  bool            browsed = (nodeClass != UA_NODECLASS_METHOD) && (browseAll(cnP, idP, &refs) == true);

  if ((browsed == false) && (nodeClass != UA_NODECLASS_METHOD))
    wP->failed = true;                                // the server did not answer: not a node with nothing in it

  //
  // Its meaning: HasDictionaryEntry -> semanticIds
  //
  if (browsed == true)
  {
    bool first = true;

    for (size_t ix = 0; ix < refs.referencesSize; ix++)
    {
      const UA_ReferenceDescription* rP = &refs.references[ix];

      if ((rP->referenceTypeId.namespaceIndex != 0) || (rP->referenceTypeId.identifierType != UA_NODEIDTYPE_NUMERIC) ||
          (rP->referenceTypeId.identifier.numeric != UA_NS0ID_HASDICTIONARYENTRY))
        continue;

      //
      // A dictionary entry named by a string (an IRDI, a URI: "0173-1#02-AAO677#002") is that string - its
      // namespace index is this server's own, and means nothing outside it. Any other id as OPC UA writes it
      //
      const UA_NodeId* entryP = &rP->nodeId.nodeId;

      bufStr(bP, first ? ",\"semanticIds\":[" : ",");

      if (entryP->identifierType == UA_NODEIDTYPE_STRING)
        bufUaString(bP, &entryP->identifier.string);
      else
      {
        char* text = nodeIdText(entryP);

        bufJsonString(bP, (text != NULL) ? text : "", (text != NULL) ? strlen(text) : 0);
        free(text);
      }

      first = false;
    }

    if (first == false)
      bufStr(bP, "]");
  }

  //
  // A Variable: its value, unit and time - a leaf. Its properties (EngineeringUnits, ...) are metadata
  //
  if (nodeClass == UA_NODECLASS_VARIABLE)
  {
    //
    // Its value - and, for a mapping tool, its DataType and AccessLevel: one Read of the three
    //
    UA_ReadValueId rv[3];

    for (int ix = 0; ix < 3; ix++)
    {
      UA_ReadValueId_init(&rv[ix]);
      rv[ix].nodeId = *idP;
    }

    rv[0].attributeId = UA_ATTRIBUTEID_VALUE;
    rv[1].attributeId = UA_ATTRIBUTEID_DATATYPE;
    rv[2].attributeId = UA_ATTRIBUTEID_ACCESSLEVEL;

    UA_ReadRequest request;
    UA_ReadRequest_init(&request);
    request.nodesToRead        = rv;
    request.nodesToReadSize    = ((wP->inventory == true) || (wP->writeBack == true)) ? 3 : 1;
    request.timestampsToReturn = UA_TIMESTAMPSTORETURN_SOURCE;

    UA_ReadResponse    response = UA_Client_Service_read(cnP->client, request);
    const UA_DataType* typeP    = NULL;
    bool               writable = false;

    if ((wP->writeBack == true) && (response.responseHeader.serviceResult == UA_STATUSCODE_GOOD) && (response.resultsSize == 3))
    {
      if ((response.results[1].hasValue == true) && (UA_Variant_hasScalarType(&response.results[1].value, &UA_TYPES[UA_TYPES_NODEID]) == true))
        typeP = UA_findDataType((const UA_NodeId*) response.results[1].value.data);

      if ((response.results[2].hasValue == true) && (UA_Variant_hasScalarType(&response.results[2].value, &UA_TYPES[UA_TYPES_BYTE]) == true))
        writable = ((*(const UA_Byte*) response.results[2].value.data & UA_ACCESSLEVELMASK_WRITE) != 0);
    }

    if ((wP->inventory == true) && (response.responseHeader.serviceResult == UA_STATUSCODE_GOOD) && (response.resultsSize == 3))
    {
      if ((response.results[1].hasValue == true) && (UA_Variant_hasScalarType(&response.results[1].value, &UA_TYPES[UA_TYPES_NODEID]) == true))
      {
        const char* typeName = browseName(cnP, (const UA_NodeId*) response.results[1].value.data);

        if (typeName != NULL)
        {
          bufStr(bP, ",\"dataType\":");
          bufJsonString(bP, typeName, strlen(typeName));
        }
      }

      if ((response.results[2].hasValue == true) && (UA_Variant_hasScalarType(&response.results[2].value, &UA_TYPES[UA_TYPES_BYTE]) == true))
      {
        UA_Byte access = *(const UA_Byte*) response.results[2].value.data;

        bufStr(bP, ((access & UA_ACCESSLEVELMASK_WRITE) != 0) ? ",\"writable\":true" : ",\"writable\":false");
      }
    }

    bufStr(bP, ",\"value\":");

    size_t valueAt = bP->len;
    char*  value   = NULL;

    if ((response.responseHeader.serviceResult == UA_STATUSCODE_GOOD) && (response.resultsSize >= 1) && (response.results[0].hasValue == true))
    {
      variantJson(bP, &response.results[0].value);

      if ((wP->inventory == false) && (bP->failed == false) && ((value = (char*) malloc(bP->len - valueAt + 1)) != NULL))
        memcpy(value, &bP->s[valueAt], bP->len - valueAt + 1);

      char iso[64];

      if ((response.results[0].hasSourceTimestamp == true) && (isoTime(response.results[0].sourceTimestamp, iso, sizeof(iso)) == true))
      {
        bufStr(bP, ",\"sourceTime\":");
        bufJsonString(bP, iso, strlen(iso));
      }
    }
    else
      bufStr(bP, "null");

    UA_ReadResponse_clear(&response);

    char code[4];

    if ((browsed == true) && (unitCode(cnP, &refs, code) == true))
    {
      bufStr(bP, ",\"unit\":");
      bufJsonString(bP, code, strlen(code));
    }

    walkVariable(wP, idP, typeP, writable, value);
  }
  else if (nodeClass == UA_NODECLASS_METHOD)
    walkMethod(cnP, wP, idP, idText, parentIdP);
  else if (browsed == true)
  {
    //
    // An Object: what it contains (children), and what it refers to (references)
    //
    bool firstChild = true;
    bool firstRef   = true;
    bool cut        = false;                          // inventory: the depth asked for ends at this node

    for (size_t ix = 0; ix < refs.referencesSize; ix++)
    {
      const UA_ReferenceDescription* rP = &refs.references[ix];

      if ((rP->isForward == false) || (rP->nodeId.serverIndex != 0))
        continue;

      bool modelClass = (rP->nodeClass == UA_NODECLASS_OBJECT) || (rP->nodeClass == UA_NODECLASS_VARIABLE) || (rP->nodeClass == UA_NODECLASS_METHOD);

      if ((isChildReference(&rP->referenceTypeId) == true) && (modelClass == true) && (wP->inventory == true) && (depth >= wP->maxDepth))
      {
        //
        // The depth asked for ends here: what is below is only said to be there - a tool asks for it next
        //
        if (cut == false)
          bufStr(bP, ",\"hasChildren\":true");
        cut = true;
        continue;
      }

      if ((isChildReference(&rP->referenceTypeId) == true) && (modelClass == true))
      {
        if ((depth >= WALK_DEPTH_MAX) || (wP->nodes >= WALK_NODES_MAX) || (wP->failed == true) || (cnP->stopping == true) || (walkVisited(wP, &rP->nodeId.nodeId) == true))
          continue;

        bufStr(bP, firstChild ? ",\"children\":[" : ",");
        walkNode(cnP, wP, &rP->nodeId.nodeId, idP, rP->nodeClass, &rP->browseName, &rP->typeDefinition, depth + 1);
        firstChild = false;
      }
    }

    if (firstChild == false)
      bufStr(bP, "]");

    for (size_t ix = 0; ix < refs.referencesSize; ix++)
    {
      const UA_ReferenceDescription* rP = &refs.references[ix];

      if ((rP->isForward == false) || (isChildReference(&rP->referenceTypeId) == true) || (isTypeReference(&rP->referenceTypeId) == true))
        continue;

      const char* refName = browseName(cnP, &rP->referenceTypeId);
      char*       target  = nodeIdText(&rP->nodeId.nodeId);

      if ((refName != NULL) && (target != NULL))
      {
        bufStr(bP, firstRef ? ",\"references\":[" : ",");
        bufStr(bP, "{\"type\":");
        bufJsonString(bP, refName, strlen(refName));
        bufStr(bP, ",\"target\":");
        bufJsonString(bP, target, strlen(target));
        bufStr(bP, "}");
        firstRef = false;
      }

      free(target);
    }

    if (firstRef == false)
      bufStr(bP, "]");
  }

  if (browsed == true)
    UA_BrowseResult_clear(&refs);

  bufStr(bP, "}");
  free(idText);
}



// -----------------------------------------------------------------------------
//
// modelSetup - an Object endpoint: its model browsed and handed over, its Variables monitored
//
static bool modelSetup(OpcuaConn* cnP, Endpoint* eP)
{
  UA_QualifiedName  name;
  UA_NodeId         typeDef = UA_NODEID_NULL;
  UA_ExpandedNodeId typeDefX;

  UA_QualifiedName_init(&name);
  UA_ExpandedNodeId_init(&typeDefX);

  if (UA_Client_readBrowseNameAttribute(cnP->client, eP->nodeId, &name) != UA_STATUSCODE_GOOD)
    return false;

  //
  // The root's type: its HasTypeDefinition reference
  //
  UA_BrowseResult refs;

  if (browseAll(cnP, &eP->nodeId, &refs) == true)     // when it fails, the walk's fails too
  {
    for (size_t ix = 0; ix < refs.referencesSize; ix++)
    {
      const UA_ReferenceDescription* rP = &refs.references[ix];

      if ((rP->referenceTypeId.namespaceIndex == 0) && (rP->referenceTypeId.identifierType == UA_NODEIDTYPE_NUMERIC) &&
          (rP->referenceTypeId.identifier.numeric == UA_NS0ID_HASTYPEDEFINITION))
      {
        UA_NodeId_copy(&rP->nodeId.nodeId, &typeDef);
        break;
      }
    }

    UA_BrowseResult_clear(&refs);
  }

  typeDefX.nodeId = typeDef;

  Walk w;

  memset(&w, 0, sizeof(w));
  w.endpoint  = eP->name;
  w.writeBack = (eP->direction == BridgeDirectionBoth);

  walkVisited(&w, &eP->nodeId);
  bufStr(&w.b, "{\"model\":");
  walkNode(cnP, &w, &eP->nodeId, NULL, UA_NODECLASS_OBJECT, &name, &typeDefX, 0);
  bufStr(&w.b, "}");

  UA_QualifiedName_clear(&name);
  UA_NodeId_clear(&typeDef);

  if (w.nodes >= WALK_NODES_MAX)
    COR_W("opcua '%s': the model under '%s' is larger than %d nodes - cut there", cnP->alias, eP->name, WALK_NODES_MAX);

  if ((w.b.failed == true) || (w.failed == true))
  {
    walkFree(&w);
    return false;
  }

  COR_V("opcua '%s': the model under '%s': %d nodes, %d variables", cnP->alias, eP->name, w.nodes, w.variables);

  //
  // Write-back: what a value published on each Variable is converted to - the model as it is now, in place
  // of the one browsed before (a reconnect browses again). Before the model is handed over: a client may
  // write as soon as the broker has made the entities
  //
  if (w.writeBack == true)
  {
    pthread_mutex_lock(&cnP->mutex);
    modelVarsDrop(cnP, eP);

    for (int ix = 0; ix < w.variables; ix++)
    {
      ModelVar* mvP = (ModelVar*) calloc(1, sizeof(ModelVar));

      if (mvP == NULL)
        break;

      mvP->nodeId   = nodeIdText(&w.variableV[ix]);
      mvP->endpoint = strdup(eP->name);
      mvP->ownerP   = eP;
      mvP->dataType = w.typeV[ix];
      mvP->writable = w.writableV[ix];
      UA_NodeId_copy(&w.variableV[ix], &mvP->id);

      if ((mvP->nodeId == NULL) || (mvP->endpoint == NULL) || (modelVarFind(cnP, mvP->nodeId) != NULL))
      {
        free(mvP->nodeId);                            // a Variable of two models: the first one's
        free(mvP->endpoint);
        UA_NodeId_clear(&mvP->id);
        free(mvP);
        continue;
      }

      mvP->next = cnP->modelVars;
      cnP->modelVars = mvP;
    }

    pthread_mutex_unlock(&cnP->mutex);
  }

  cnP->receiveFunc(cnP->alias, eP->name, w.b.s, 0);

  for (int ix = 0; ix < w.variables; ix++)
  {
    char* idText = nodeIdText(&w.variableV[ix]);

    if (idText != NULL)
    {
      monitor(cnP, &w.variableV[ix], eP, idText, true, w.valueV[ix]);
      w.valueV[ix] = NULL;
      free(idText);
    }
  }

  walkFree(&w);
  return true;
}



// -----------------------------------------------------------------------------
//
// endpointRefused - an endpoint that is not carried on this connection, and why; 'refused': it never can be, as the server is
//
static void endpointRefused(OpcuaConn* cnP, Endpoint* eP, bool refused, const char* reason)
{
  COR_W("opcua '%s': %s", cnP->alias, reason);

  pthread_mutex_lock(&cnP->mutex);
  eP->refused = refused;
  pthread_mutex_unlock(&cnP->mutex);

  if (cnP->statusFunc != NULL)
    cnP->statusFunc(cnP->alias, eP->name, false, reason);
}



// -----------------------------------------------------------------------------
//
// endpointSetup - what the endpoint is, and carrying it: a Variable monitored, an Object's model handed over
//
static void endpointSetup(OpcuaConn* cnP, Endpoint* eP)
{
  UA_NodeClass nodeClass = UA_NODECLASS_UNSPECIFIED;
  UA_StatusCode sc       = UA_Client_readNodeClassAttribute(cnP->client, eP->nodeId, &nodeClass);
  char          reason[256];

  //
  // No such node only when the server says so - any other failure is the server not answering, and the node may well be there
  //
  if ((sc == UA_STATUSCODE_BADNODEIDUNKNOWN) || (sc == UA_STATUSCODE_BADNODEIDINVALID))
  {
    snprintf(reason, sizeof(reason), "the OPC UA server has no node '%s' (%s)", eP->name, UA_StatusCode_name(sc));
    endpointRefused(cnP, eP, true, reason);
    return;
  }

  if (sc != UA_STATUSCODE_GOOD)
  {
    snprintf(reason, sizeof(reason), "the OPC UA server did not answer the read of '%s' (%s)", eP->name, UA_StatusCode_name(sc));
    endpointRefused(cnP, eP, false, reason);
    return;
  }

  if (nodeClass == UA_NODECLASS_VARIABLE)
  {
    UA_NodeId dataTypeId = UA_NODEID_NULL;

    if (UA_Client_readDataTypeAttribute(cnP->client, eP->nodeId, &dataTypeId) == UA_STATUSCODE_GOOD)
    {
      pthread_mutex_lock(&cnP->mutex);
      eP->dataType = UA_findDataType(&dataTypeId);
      eP->kind     = EndpointVariable;
      pthread_mutex_unlock(&cnP->mutex);
    }

    UA_NodeId_clear(&dataTypeId);

    sc = monitor(cnP, &eP->nodeId, eP, eP->name, false, NULL);

    if (sc != UA_STATUSCODE_GOOD)
    {
      snprintf(reason, sizeof(reason), "the OPC UA server does not monitor '%s' (%s)", eP->name, UA_StatusCode_name(sc));
      endpointRefused(cnP, eP, false, reason);
      return;
    }
  }
  else if (nodeClass == UA_NODECLASS_OBJECT)
  {
    pthread_mutex_lock(&cnP->mutex);
    eP->kind = EndpointModel;
    pthread_mutex_unlock(&cnP->mutex);

    if (modelSetup(cnP, eP) == false)
    {
      snprintf(reason, sizeof(reason), "the model under '%s' could not be read", eP->name);
      endpointRefused(cnP, eP, false, reason);
      return;
    }
  }
  else
  {
    snprintf(reason, sizeof(reason), "'%s' is neither a Variable (a value) nor an Object (a model)", eP->name);
    endpointRefused(cnP, eP, true, reason);
    return;
  }

  pthread_mutex_lock(&cnP->mutex);
  eP->ready = true;
  pthread_mutex_unlock(&cnP->mutex);

  if (cnP->statusFunc != NULL)
    cnP->statusFunc(cnP->alias, eP->name, true, NULL);
}



// -----------------------------------------------------------------------------
//
// notConnected - why an inventory cannot be answered: the reason the server cannot be reached, when a connect
// failed; else that there is no connection. On a broker thread or the client's, with the mutex not held
//
static void notConnected(OpcuaConn* cnP, char* buf, int bufLen)
{
  pthread_mutex_lock(&cnP->mutex);

  if (cnP->unreachableReason[0] != 0)
    snprintf(buf, bufLen, "%s", cnP->unreachableReason);
  else
    snprintf(buf, bufLen, "not connected to the OPC UA server %s", cnP->serverUrl);

  pthread_mutex_unlock(&cnP->mutex);
}



// -----------------------------------------------------------------------------
//
// inventoryRun - an inventory asked for, on the client's thread: the tree from 'from', 'depth' levels down
//
static void inventoryRun(OpcuaConn* cnP, InventoryReq* reqP)
{
  UA_NodeId from = UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);

  reqP->r = BRIDGE_ERR;

  if ((reqP->from != NULL) && (UA_NodeId_parse(&from, UA_STRING(reqP->from)) != UA_STATUSCODE_GOOD))
  {
    snprintf(reqP->err, sizeof(reqP->err), "'%s' is not an OPC UA NodeId", reqP->from);
    reqP->r = BRIDGE_NOT_FOUND;
    return;
  }

  UA_NodeClass      nodeClass = UA_NODECLASS_UNSPECIFIED;
  UA_QualifiedName  name;
  UA_ExpandedNodeId typeDef;

  UA_QualifiedName_init(&name);
  UA_ExpandedNodeId_init(&typeDef);

  UA_StatusCode sc = UA_Client_readNodeClassAttribute(cnP->client, from, &nodeClass);

  if (sc == UA_STATUSCODE_GOOD)
    sc = UA_Client_readBrowseNameAttribute(cnP->client, from, &name);

  //
  // Not found only when the server says the node is not there - any other failure (the connection lost
  // during the read, a timeout) is the server not answering, and the node may well be there
  //
  if ((sc == UA_STATUSCODE_BADNODEIDUNKNOWN) || (sc == UA_STATUSCODE_BADNODEIDINVALID))
  {
    snprintf(reqP->err, sizeof(reqP->err), "the OPC UA server has no node '%s' (%s)", (reqP->from != NULL) ? reqP->from : "Objects", UA_StatusCode_name(sc));
    reqP->r = BRIDGE_NOT_FOUND;
    UA_NodeId_clear(&from);
    return;
  }

  if (sc != UA_STATUSCODE_GOOD)
  {
    snprintf(reqP->err, sizeof(reqP->err), "the OPC UA server did not answer the read of '%s' (%s)", (reqP->from != NULL) ? reqP->from : "Objects", UA_StatusCode_name(sc));
    UA_QualifiedName_clear(&name);
    UA_NodeId_clear(&from);
    return;
  }

  //
  // Its type - the HasTypeDefinition reference
  //
  UA_BrowseResult refs;

  if (browseAll(cnP, &from, &refs) == true)
  {
    for (size_t ix = 0; ix < refs.referencesSize; ix++)
    {
      const UA_ReferenceDescription* rP = &refs.references[ix];

      if ((rP->referenceTypeId.namespaceIndex == 0) && (rP->referenceTypeId.identifierType == UA_NODEIDTYPE_NUMERIC) &&
          (rP->referenceTypeId.identifier.numeric == UA_NS0ID_HASTYPEDEFINITION))
      {
        UA_ExpandedNodeId_copy(&rP->nodeId, &typeDef);
        break;
      }
    }

    UA_BrowseResult_clear(&refs);
  }

  Walk w;

  memset(&w, 0, sizeof(w));
  w.inventory = true;
  w.maxDepth  = reqP->depth;

  walkVisited(&w, &from);
  walkNode(cnP, &w, &from, NULL, nodeClass, &name, &typeDef, 0);

  if (w.failed == true)
    snprintf(reqP->err, sizeof(reqP->err), "the OPC UA server did not answer the browse of '%s'", (reqP->from != NULL) ? reqP->from : "Objects");
  else if (w.b.failed == false)
  {
    reqP->json = w.b.s;
    w.b.s      = NULL;
    reqP->r    = BRIDGE_OK;
  }
  else
    snprintf(reqP->err, sizeof(reqP->err), "out of memory");

  walkFree(&w);
  UA_QualifiedName_clear(&name);
  UA_ExpandedNodeId_clear(&typeDef);
  UA_NodeId_clear(&from);
}



// -----------------------------------------------------------------------------
//
// inventoryDone - the request answered: the asker is woken - or, gone, the request freed
//
static void inventoryDone(OpcuaConn* cnP, InventoryReq* reqP)
{
  pthread_mutex_lock(&cnP->mutex);

  bool abandoned = reqP->abandoned;

  reqP->done = true;
  pthread_cond_signal(&reqP->cond);

  pthread_mutex_unlock(&cnP->mutex);

  if (abandoned == true)
  {
    free(reqP->json);
    free(reqP->from);
    pthread_cond_destroy(&reqP->cond);
    free(reqP);
  }
}



static void callFailed(OpcuaConn* cnP, Op* opP, const char* fmt, ...);   // below, with callRun



// -----------------------------------------------------------------------------
//
// inventoriesRefuse - the queued inventories (and Calls) answered "not connected", on the client's thread while it has no
// connection: one asked for just before the connection was found lost would else wait out its timeout. The
// other queued calls stay queued, for the connection that comes back
//
static void inventoriesRefuse(OpcuaConn* cnP)
{
  Op* refusedP = NULL;

  pthread_mutex_lock(&cnP->mutex);

  Op** opPP = &cnP->opsHead;
  Op*  prevP = NULL;

  while (*opPP != NULL)
  {
    Op* opP = *opPP;

    if ((opP->type == OpInventory) || (opP->type == OpCall))
    {
      *opPP      = opP->next;
      opP->next  = refusedP;
      refusedP   = opP;
      if (cnP->opsTail == opP)
        cnP->opsTail = prevP;
      continue;
    }

    prevP = opP;
    opPP  = &opP->next;
  }

  pthread_mutex_unlock(&cnP->mutex);

  while (refusedP != NULL)
  {
    Op* nextP = refusedP->next;

    if (refusedP->type == OpCall)
      callFailed(cnP, refusedP, "the OPC UA server cannot be reached");   // not run later: whoever asked has been told
    else
    {
      notConnected(cnP, refusedP->invP->err, sizeof(refusedP->invP->err));
      inventoryDone(cnP, refusedP->invP);
      opFree(refusedP);
    }

    refusedP = nextP;
  }
}



static void callRun(OpcuaConn* cnP, Op* opP);                       // below, with what converts a call's arguments
static void endpointDrop(OpcuaConn* cnP, Endpoint* eP);   // below, with opcuaTransportEndpointDel



// -----------------------------------------------------------------------------
//
// modelVarWrite - a write-back to a Variable of a model, on the client's thread
//
static void modelVarWrite(OpcuaConn* cnP, Op* opP)
{
  pthread_mutex_lock(&cnP->mutex);

  ModelVar* mvP = modelVarFind(cnP, opP->endpoint);
  UA_NodeId id;

  UA_NodeId_init(&id);

  if (mvP != NULL)
    UA_NodeId_copy(&mvP->id, &id);

  pthread_mutex_unlock(&cnP->mutex);

  if (mvP == NULL)
    return;                                           // the model was browsed again in between, without it

  UA_StatusCode sc = UA_Client_writeValueAttribute(cnP->client, id, &opP->value);

  UA_NodeId_clear(&id);

  if (sc != UA_STATUSCODE_GOOD)
  {
    COR_W("opcua '%s': writing '%s' failed (%s)", cnP->alias, opP->endpoint, UA_StatusCode_name(sc));
    return;
  }

  Buf b = { NULL, 0, 0, false };

  variantJson(&b, &opP->value);

  pthread_mutex_lock(&cnP->mutex);

  mvP = modelVarFind(cnP, opP->endpoint);

  if ((mvP != NULL) && (b.failed == false))
  {
    free(mvP->lastWritten);
    mvP->lastWritten = b.s;
    b.s              = NULL;
  }

  pthread_mutex_unlock(&cnP->mutex);
  free(b.s);
}



// -----------------------------------------------------------------------------
//
// opsRun - the queued broker calls, on the client's thread
//
static void opsRun(OpcuaConn* cnP)
{
  pthread_mutex_lock(&cnP->mutex);
  Op* opP = cnP->opsHead;
  cnP->opsHead = NULL;
  cnP->opsTail = NULL;
  pthread_mutex_unlock(&cnP->mutex);

  while (opP != NULL)
  {
    Op* nextP = opP->next;

    if (opP->type == OpCall)
    {
      callRun(cnP, opP);                                   // takes the op over: it is freed when the Call is answered
      opP = nextP;
      continue;
    }

    if (opP->type == OpInventory)
    {
      if (cnP->connected == true)
        inventoryRun(cnP, opP->invP);
      else
        notConnected(cnP, opP->invP->err, sizeof(opP->invP->err));

      inventoryDone(cnP, opP->invP);
      opFree(opP);
      opP = nextP;
      continue;
    }

    if (opP->type == OpDel)
    {
      endpointDrop(cnP, opP->endpointP);
      opFree(opP);
      opP = nextP;
      continue;
    }

    pthread_mutex_lock(&cnP->mutex);
    Endpoint* eP = endpointFind(cnP, opP->endpoint);
    pthread_mutex_unlock(&cnP->mutex);

    if ((opP->type == OpAdd) && (eP != NULL) && (cnP->connected == true) && (eP->ready == false) && (eP->refused == false))
      endpointSetup(cnP, eP);
    else if ((opP->type == OpWrite) && (eP == NULL) && (cnP->connected == true))
      modelVarWrite(cnP, opP);
    else if ((opP->type == OpWrite) && (eP != NULL) && (cnP->connected == true))
    {
      UA_StatusCode sc = UA_Client_writeValueAttribute(cnP->client, eP->nodeId, &opP->value);

      if (sc != UA_STATUSCODE_GOOD)
        COR_W("opcua '%s': writing '%s' failed (%s)", cnP->alias, eP->name, UA_StatusCode_name(sc));
      else
      {
        //
        // Its echo is not a sample: kept as the server will report it - rendered from the value written,
        // not as the broker spelled it ("70" and "70.0" are one value)
        //
        Buf b = { NULL, 0, 0, false };

        variantJson(&b, &opP->value);

        pthread_mutex_lock(&cnP->mutex);
        free(eP->lastWritten);
        eP->lastWritten = (b.failed == false) ? b.s : NULL;
        pthread_mutex_unlock(&cnP->mutex);

        if (b.failed == true)
          free(b.s);
      }
    }

    opFree(opP);
    opP = nextP;
  }
}



// -----------------------------------------------------------------------------
//
// unreachable - no connection, and why: each endpoint dormant with the reason. Said once, not on every retry - to an endpoint
// added since the last one too
//
// The broker is called with no lock of ours held: a broker thread may be inside opcuaTransportSend, waiting for it
//
static void unreachable(OpcuaConn* cnP, const char* reason)
{
  bool news = (strcmp(reason, cnP->unreachableReason) != 0);

  if (news == true)
  {
    pthread_mutex_lock(&cnP->mutex);                  // read by a broker thread too (notConnected)
    snprintf(cnP->unreachableReason, sizeof(cnP->unreachableReason), "%s", reason);
    pthread_mutex_unlock(&cnP->mutex);
    COR_W("opcua '%s': %s", cnP->alias, reason);
  }

  for (Endpoint* eP = endpointNext(cnP, NULL); eP != NULL; eP = endpointNext(cnP, eP))
  {
    if ((news == false) && (eP->unreachableTold == true))
      continue;

    eP->unreachableTold = true;
    if (cnP->statusFunc != NULL)
      cnP->statusFunc(cnP->alias, eP->name, false, reason);
  }
}



// -----------------------------------------------------------------------------
//
// connect - connect, subscribe, and set every endpoint up again; false: the server cannot be reached
//
static bool connect(OpcuaConn* cnP)
{
  UA_StatusCode sc = UA_Client_connect(cnP->client, cnP->serverUrl);
  char          reason[256];

  if (sc != UA_STATUSCODE_GOOD)
  {
    //
    // Not there, or there and saying no - a wrong password or an untrusted certificate is not a network
    // problem, and the reason must not send anyone looking for one
    //
    bool network = (sc == UA_STATUSCODE_BADCONNECTIONREJECTED) || (sc == UA_STATUSCODE_BADCONNECTIONCLOSED) ||
                   (sc == UA_STATUSCODE_BADTIMEOUT) || (sc == UA_STATUSCODE_BADCOMMUNICATIONERROR) ||
                   (sc == UA_STATUSCODE_BADNOTCONNECTED) || (sc == UA_STATUSCODE_BADDISCONNECT) ||
                   (sc == UA_STATUSCODE_BADSECURECHANNELCLOSED) || (sc == UA_STATUSCODE_BADSERVERNOTCONNECTED) ||
                   (sc == UA_STATUSCODE_BADTCPENDPOINTURLINVALID) || (sc == UA_STATUSCODE_BADRESOURCEUNAVAILABLE);

    if (network == true)
      snprintf(reason, sizeof(reason), "the OPC UA server %s cannot be reached (%s)", cnP->serverUrl, UA_StatusCode_name(sc));
    else
      snprintf(reason, sizeof(reason), "the OPC UA server %s refused the connection (%s)", cnP->serverUrl, UA_StatusCode_name(sc));

    unreachable(cnP, reason);
    return false;
  }

  UA_CreateSubscriptionRequest request = UA_CreateSubscriptionRequest_default();

  request.requestedPublishingInterval = cnP->publishingIntervalMs;

  UA_CreateSubscriptionResponse response = UA_Client_Subscriptions_create(cnP->client, request, NULL, NULL, NULL);

  if (response.responseHeader.serviceResult != UA_STATUSCODE_GOOD)
  {
    snprintf(reason, sizeof(reason), "the OPC UA server %s gives no subscription (%s)", cnP->serverUrl, UA_StatusCode_name(response.responseHeader.serviceResult));
    UA_Client_disconnect(cnP->client);
    unreachable(cnP, reason);
    return false;
  }

  pthread_mutex_lock(&cnP->mutex);
  cnP->unreachableReason[0] = 0;
  pthread_mutex_unlock(&cnP->mutex);

  cnP->subscriptionId = response.subscriptionId;
  connectedSet(cnP, true);
  COR_V("opcua '%s': connected to %s", cnP->alias, cnP->serverUrl);

  //
  // Every endpoint, again: after a reconnect the server's subscription is new, and a model may have changed
  //
  pthread_mutex_lock(&cnP->mutex);
  for (Endpoint* eP = cnP->endpoints; eP != NULL; eP = eP->next)
  {
    eP->ready   = false;
    eP->refused = false;
  }
  pthread_mutex_unlock(&cnP->mutex);

  for (Endpoint* eP = endpointNext(cnP, NULL); (eP != NULL) && (cnP->stopping == false); eP = endpointNext(cnP, eP))
    endpointSetup(cnP, eP);

  return true;
}



// -----------------------------------------------------------------------------
//
// disconnected - the connection is gone: everything set up on it is
//
static void disconnected(OpcuaConn* cnP)
{
  connectedSet(cnP, false);
  cnP->subscriptionId = 0;
  UA_Client_disconnect(cnP->client);                  // the items' contexts after it: what the server had sent already is still taken in there
  itemsClear(cnP);
  nameCacheClear(cnP);
}



// -----------------------------------------------------------------------------
//
// clientThread -
//
static void* clientThread(void* arg)
{
  OpcuaConn* cnP = (OpcuaConn*) arg;

  while (cnP->stopping == false)
  {
    if (cnP->connected == false)
    {
      if (connect(cnP) == false)
      {
        for (int ix = 0; (ix < 20) && (cnP->stopping == false); ix++)   // 2 s between attempts, stopping in 100 ms
        {
          inventoriesRefuse(cnP);
          usleep(100 * 1000);
        }
        continue;
      }
    }

    opsRun(cnP);

    UA_StatusCode sc = UA_Client_run_iterate(cnP->client, 50);

    UA_SecureChannelState channelState;
    UA_SessionState       sessionState;
    UA_StatusCode         connectStatus;

    UA_Client_getState(cnP->client, &channelState, &sessionState, &connectStatus);

    if ((sc != UA_STATUSCODE_GOOD) || (sessionState != UA_SESSIONSTATE_ACTIVATED))
    {
      COR_W("opcua '%s': the connection to %s is lost (%s) - reconnecting", cnP->alias, cnP->serverUrl, UA_StatusCode_name((sc != UA_STATUSCODE_GOOD) ? sc : connectStatus));
      disconnected(cnP);
    }
  }

  if (cnP->connected == true)
    disconnected(cnP);

  return NULL;
}



// -----------------------------------------------------------------------------
//
// numberMember - a positive number member of "server", or 'dflt'
//
static double numberMember(CorNode* serverP, const char* name, double dflt)
{
  CorNode* nP = (serverP != NULL) ? corTreeLookup(serverP, name) : NULL;

  if ((nP != NULL) && (nP->type == CorInt) && (nP->value.i > 0))
    return (double) nP->value.i;

  if ((nP != NULL) && (nP->type == CorFloat) && (nP->value.f > 0))
    return nP->value.f;

  if (nP != NULL)
    COR_W("opcua: server.%s is not a positive number - %g", name, dflt);

  return dflt;
}



// -----------------------------------------------------------------------------
//
// connFree - a connection that has no thread (never started, or joined): everything of it freed
//
static void connFree(OpcuaConn* cnP)
{
  if (cnP->client != NULL)
    UA_Client_delete(cnP->client);                    // the logger is the connection's, with no clear() to call

  while (cnP->endpoints != NULL)
  {
    Endpoint* nextP = cnP->endpoints->next;

    free(cnP->endpoints->name);
    free(cnP->endpoints->lastWritten);
    UA_NodeId_clear(&cnP->endpoints->nodeId);
    free(cnP->endpoints);

    cnP->endpoints = nextP;
  }

  //
  // A Call not made yet ends here, failed - the broker's Service Execution would wait for it for ever. At the
  // broker's shutdown nothing is told: the plugin has let go of the broker before (callFunc does nothing)
  //
  while (cnP->opsHead != NULL)
  {
    Op* nextP = cnP->opsHead->next;

    if (cnP->opsHead->type == OpCall)
      callFailed(cnP, cnP->opsHead, "the Bridge was changed or deleted before the method was called");
    else
    {
      if (cnP->opsHead->type == OpInventory)
        inventoryDone(cnP, cnP->opsHead->invP);       // its asker gave up on it: it is freed here
      opFree(cnP->opsHead);
    }

    cnP->opsHead = nextP;
  }

  modelVarsDrop(cnP, NULL);
  itemsClear(cnP);
  nameCacheClear(cnP);
  pthread_mutex_destroy(&cnP->mutex);

  free(cnP->serverUrl);
  free(cnP->urlPrefix);
  free(cnP->alias);
  free(cnP);
}



// -----------------------------------------------------------------------------
//
// opcuaTransportOpen -
//
OpcuaConn* opcuaTransportOpen(const char* alias, bool fileBridge, CorNode* serverP, OpcuaReceiveFunc receiveF, OpcuaStatusFunc statusF, char* errBuf, int errBufLen)
{
  CorNode* urlP = ((serverP != NULL) && (serverP->type == CorObject)) ? corTreeLookup(serverP, "url") : NULL;

  if ((urlP == NULL) || (urlP->type != CorString) || (strncmp(urlP->value.s, "opc.tcp://", 10) != 0))
  {
    snprintf(errBuf, errBufLen, "\"server\": { \"url\": \"opc.tcp://<host>:<port>\" } is missing");
    return NULL;
  }

  OpcuaConn* cnP = (OpcuaConn*) calloc(1, sizeof(OpcuaConn));

  if (cnP == NULL)
  {
    snprintf(errBuf, errBufLen, "out of memory");
    return NULL;
  }

  pthread_mutex_init(&cnP->mutex, NULL);

  int prefixLen = (fileBridge == true) ? 1 : strlen(alias) + 2;

  cnP->alias                = strdup(alias);
  cnP->urlPrefix            = (char*) malloc(prefixLen);
  cnP->serverUrl            = strdup(urlP->value.s);
  cnP->publishingIntervalMs = numberMember(serverP, "publishingIntervalMs", 500);
  cnP->samplingIntervalMs   = numberMember(serverP, "samplingIntervalMs",   250);
  cnP->receiveFunc          = receiveF;
  cnP->statusFunc           = statusF;

  if ((cnP->alias == NULL) || (cnP->urlPrefix == NULL) || (cnP->serverUrl == NULL))
  {
    snprintf(errBuf, errBufLen, "out of memory");
    connFree(cnP);
    return NULL;
  }

  snprintf(cnP->urlPrefix, prefixLen, "%s%s", (fileBridge == true) ? "" : alias, (fileBridge == true) ? "" : "/");

  //
  // open62541's own log lines go to the broker's log - warnings and errors (uaLog). The logger is in the
  // configuration BEFORE the client is made from it: the event loop and the security policies keep the
  // logger they are given, and UA_Client_new() would make them with its own. The connection's, and no
  // clear(): the client's to use, not to free
  //
  cnP->logger.log     = uaLog;
  cnP->logger.context = cnP;
  cnP->logger.clear   = NULL;

  UA_ClientConfig config;

  memset(&config, 0, sizeof(config));
  config.logging = &cnP->logger;

  if (opcuaSecurityConfigure(serverP, &config, errBuf, errBufLen) == false)   // the defaults, the SecureChannel, the user
  {
    UA_ClientConfig_clear(&config);
    connFree(cnP);
    return NULL;
  }

  config.timeout       = 2000;                        // ms - a service call that waits longer has failed
  config.clientContext = cnP;                         // what the callbacks get back (UA_Client_getContext)

  cnP->client = UA_Client_newWithConfig(&config);     // the config moves into the client

  if (cnP->client == NULL)
  {
    snprintf(errBuf, errBufLen, "cannot make an OPC UA client");
    connFree(cnP);
    return NULL;
  }

  if (pthread_create(&cnP->clientThreadId, NULL, clientThread, cnP) != 0)
  {
    snprintf(errBuf, errBufLen, "cannot start the client's thread");
    connFree(cnP);
    return NULL;
  }

  cnP->clientThreadRunning = true;
  return cnP;
}



// -----------------------------------------------------------------------------
//
// opcuaTransportClose -
//
void opcuaTransportClose(OpcuaConn* cnP)
{
  if (cnP == NULL)
    return;

  cnP->stopping = true;

  if (cnP->clientThreadRunning == true)
  {
    pthread_join(cnP->clientThreadId, NULL);          // after this no callback of the connection runs
    cnP->clientThreadRunning = false;
  }

  connFree(cnP);
}



// -----------------------------------------------------------------------------
//
// opcuaTransportEndpointAdd -
//
int opcuaTransportEndpointAdd(OpcuaConn* cnP, const char* endpoint, BridgeDirection direction, const char** whyP)
{
  UA_NodeId nodeId;

  if (UA_NodeId_parse(&nodeId, UA_STRING((char*) endpoint)) != UA_STATUSCODE_GOOD)
  {
    *whyP = "not an OPC UA NodeId (ns=<namespace>;i=<number>, ns=<namespace>;s=<string>, ...)";
    return BRIDGE_BAD_INPUT;
  }

  Endpoint* eP  = (Endpoint*) calloc(1, sizeof(Endpoint));
  Op*       opP = opNew(OpAdd, endpoint);

  if ((eP == NULL) || (opP == NULL) || ((eP->name = strdup(endpoint)) == NULL))
  {
    if (eP != NULL)  free(eP);
    if (opP != NULL) opFree(opP);
    UA_NodeId_clear(&nodeId);
    *whyP = "out of memory";
    return BRIDGE_ERR;
  }

  eP->nodeId    = nodeId;
  eP->direction = direction;

  pthread_mutex_lock(&cnP->mutex);

  if (endpointFind(cnP, endpoint) != NULL)
  {
    pthread_mutex_unlock(&cnP->mutex);
    free(eP->name);
    UA_NodeId_clear(&eP->nodeId);
    free(eP);
    opFree(opP);
    *whyP = "the endpoint is carried already";
    return BRIDGE_BAD_INPUT;
  }

  eP->next  = cnP->endpoints;
  cnP->endpoints = eP;
  opQueue(cnP, opP);

  pthread_mutex_unlock(&cnP->mutex);
  return BRIDGE_OK;
}



// -----------------------------------------------------------------------------
//
// opcuaTransportEndpointDel - on a broker thread: the Endpoint marked deleted - found no more, so the same endpoint
// may be added again at once - and handed to the client's thread, which deletes its monitored items and frees it
// (endpointDrop): the client's thread may be using it right now
//
int opcuaTransportEndpointDel(OpcuaConn* cnP, const char* endpoint)
{
  Op* opP = opNew(OpDel, NULL);

  if (opP == NULL)
    return BRIDGE_ERR;

  pthread_mutex_lock(&cnP->mutex);

  Endpoint* eP = endpointFind(cnP, endpoint);

  if (eP == NULL)
  {
    pthread_mutex_unlock(&cnP->mutex);
    free(opP);
    return BRIDGE_NOT_FOUND;
  }

  eP->deleted    = true;
  opP->endpointP = eP;

  opQueue(cnP, opP);

  pthread_mutex_unlock(&cnP->mutex);
  return BRIDGE_OK;
}



// -----------------------------------------------------------------------------
//
// endpointDrop - the client's thread: a deleted Endpoint's monitored items deleted on the server, its model's
// Variables forgotten, and the Endpoint out of the list and freed
//
static void endpointDrop(OpcuaConn* cnP, Endpoint* eP)
{
  ItemContext** prevPP = &cnP->items;

  while (*prevPP != NULL)
  {
    ItemContext* icP = *prevPP;

    if (icP->ownerP != eP)
    {
      prevPP = &icP->next;
      continue;
    }

    //
    // Synchronous: once it returns, no notification of the item calls dataChange with its context
    //
    if ((cnP->connected == true) && (icP->monitoredItemId != 0))
      UA_Client_MonitoredItems_deleteSingle(cnP->client, cnP->subscriptionId, icP->monitoredItemId);

    *prevPP = icP->next;
    free(icP->endpoint);
    free(icP->nodeId);
    free(icP->modelValue);
    free(icP);
  }

  pthread_mutex_lock(&cnP->mutex);

  modelVarsDrop(cnP, eP);

  for (Endpoint** ePP = &cnP->endpoints; *ePP != NULL; ePP = &(*ePP)->next)
  {
    if (*ePP == eP)
    {
      *ePP = eP->next;
      break;
    }
  }

  pthread_mutex_unlock(&cnP->mutex);

  free(eP->name);
  free(eP->lastWritten);
  UA_NodeId_clear(&eP->nodeId);
  free(eP);
}



// -----------------------------------------------------------------------------
//
// integerOf - a JSON number (up to endP; 'd' as a double) as an integer from min to max: *iP, and *nP for one that is not
// negative; false: it is none. Its digits are read as an integer: a double has not all of an Int64's
//
static bool integerOf(const char* json, const char* endP, double d, int64_t min, uint64_t max, int64_t* iP, uint64_t* nP)
{
  bool        negative = (json[0] == '-');
  const char* digits   = (negative == true) ? &json[1] : json;
  uint64_t    n;

  if (&digits[strspn(digits, "0123456789")] == endP)
  {
    errno = 0;
    n     = strtoull(digits, NULL, 10);
    if (errno != 0)
      return false;
  }
  else                                                // 7.0, 2e3
  {
    d = fabs(d);

    if (d >= 18446744073709551616.0)
      return false;

    n = (uint64_t) d;
    if ((double) n != d)
      return false;
  }

  if (n > ((negative == true) ? (uint64_t) 0 - (uint64_t) min : max))
    return false;

  *nP = n;
  *iP = (negative == true) ? (int64_t) (0 - n) : (int64_t) n;
  return true;
}



// -----------------------------------------------------------------------------
//
// stringToVariant - a JSON string as a String
//
static bool stringToVariant(const char* json, UA_Variant* vP)
{
  CorAlloc ka;
  CorJson  cj;
  char     kaBuf[1024];
  char*    copy = strdup(json);                       // the parse writes into its text

  if (copy == NULL)
    return false;

  corAllocBufferInit(&ka, kaBuf, sizeof(kaBuf), 1024, NULL, "opcua string");
  corJsonCreate(&cj, &ka);

  CorNode* stringP = corJsonParse(&cj, copy);
  bool     ok      = false;

  if ((stringP != NULL) && (stringP->type == CorString))
  {
    UA_String s = UA_STRING(stringP->value.s);

    ok = (UA_Variant_setScalarCopy(vP, &s, &UA_TYPES[UA_TYPES_STRING]) == UA_STATUSCODE_GOOD);
  }

  corAllocBufferReset(&ka, false);
  free(copy);
  return ok;
}



// -----------------------------------------------------------------------------
//
// jsonToVariant - a published value, as the node's DataType; false: it does not fit
//
static bool jsonToVariant(const char* json, const UA_DataType* typeP, UA_Variant* vP)
{
  while ((*json == ' ') || (*json == '\t') || (*json == '\n'))
    json++;

  if (typeP == &UA_TYPES[UA_TYPES_BOOLEAN])
  {
    UA_Boolean b;

    if (strncmp(json, "true", 4) == 0)
      b = true;
    else if (strncmp(json, "false", 5) == 0)
      b = false;
    else
      return false;

    return UA_Variant_setScalarCopy(vP, &b, typeP) == UA_STATUSCODE_GOOD;
  }

  if (typeP == &UA_TYPES[UA_TYPES_STRING])
    return stringToVariant(json, vP);

  char*  endP;
  double d    = strtod(json, &endP);
  char*  restP = endP;

  while ((*restP == ' ') || (*restP == '\t') || (*restP == '\n'))
    restP++;

  if ((endP == json) || (*restP != 0) || (isfinite(d) == 0))
    return false;

  //
  // A number: as the node's numeric type - an integer type takes an integral value within its range
  //
  union { UA_SByte sb; UA_Byte b; UA_Int16 i16; UA_UInt16 u16; UA_Int32 i32; UA_UInt32 u32; UA_Int64 i64; UA_UInt64 u64; UA_Float f; UA_Double d; } u;
  int64_t  i = 0;
  uint64_t n = 0;

  switch (typeP->typeKind)
  {
  case UA_DATATYPEKIND_DOUBLE:  u.d   = d;                                                                        break;
  case UA_DATATYPEKIND_FLOAT:   u.f   = (UA_Float) d;  if (isfinite(u.f) == 0)                      return false; break;
  case UA_DATATYPEKIND_SBYTE:   if (integerOf(json, endP, d, INT8_MIN,  INT8_MAX,   &i, &n) == false) return false; u.sb  = (UA_SByte) i;  break;
  case UA_DATATYPEKIND_BYTE:    if (integerOf(json, endP, d, 0,         UINT8_MAX,  &i, &n) == false) return false; u.b   = (UA_Byte) n;   break;
  case UA_DATATYPEKIND_INT16:   if (integerOf(json, endP, d, INT16_MIN, INT16_MAX,  &i, &n) == false) return false; u.i16 = (UA_Int16) i;  break;
  case UA_DATATYPEKIND_UINT16:  if (integerOf(json, endP, d, 0,         UINT16_MAX, &i, &n) == false) return false; u.u16 = (UA_UInt16) n; break;
  case UA_DATATYPEKIND_INT32:   if (integerOf(json, endP, d, INT32_MIN, INT32_MAX,  &i, &n) == false) return false; u.i32 = (UA_Int32) i;  break;
  case UA_DATATYPEKIND_UINT32:  if (integerOf(json, endP, d, 0,         UINT32_MAX, &i, &n) == false) return false; u.u32 = (UA_UInt32) n; break;
  case UA_DATATYPEKIND_INT64:   if (integerOf(json, endP, d, INT64_MIN, INT64_MAX,  &i, &n) == false) return false; u.i64 = (UA_Int64) i;  break;
  case UA_DATATYPEKIND_UINT64:  if (integerOf(json, endP, d, 0,         UINT64_MAX, &i, &n) == false) return false; u.u64 = (UA_UInt64) n; break;
  default:                                                                                          return false;
  }

  return UA_Variant_setScalarCopy(vP, &u, typeP) == UA_STATUSCODE_GOOD;
}



// -----------------------------------------------------------------------------
//
// callFailed - a Call that did not happen, or failed: told, and the op freed
//
static void callFailed(OpcuaConn* cnP, Op* opP, const char* fmt, ...)
{
  char    why[512];
  va_list args;

  va_start(args, fmt);
  vsnprintf(why, sizeof(why), fmt, args);
  va_end(args);

  COR_V("opcua '%s': the Call of '%s' for execution '%s' failed: %s", cnP->alias, opP->endpoint, opP->executionId, why);

  if ((callFunc != NULL))
    callFunc(cnP->alias, opP->executionId, false, NULL, why);

  opFree(opP);
}



// -----------------------------------------------------------------------------
//
// methodArguments - a method's InputArguments or OutputArguments property, read: its Arguments (the caller
// clears *vP) - empty when the property is not there: a method without such arguments. false: the server did not answer
//
static bool methodArguments(OpcuaConn* cnP, const UA_NodeId* methodIdP, const char* which, UA_Variant* vP)
{
  UA_BrowseResult refs;

  UA_Variant_init(vP);

  if (browseAll(cnP, methodIdP, &refs) == false)
    return false;

  bool ok = true;

  for (size_t ix = 0; (ix < refs.referencesSize) && (ok == true) && (vP->type == NULL); ix++)
  {
    const UA_ReferenceDescription* rP = &refs.references[ix];

    if ((rP->isForward == false) || (rP->referenceTypeId.namespaceIndex != 0) || (rP->referenceTypeId.identifierType != UA_NODEIDTYPE_NUMERIC) ||
        (rP->referenceTypeId.identifier.numeric != UA_NS0ID_HASPROPERTY))
      continue;

    if ((rP->browseName.name.length != strlen(which)) || (memcmp(rP->browseName.name.data, which, rP->browseName.name.length) != 0))
      continue;

    ok = (UA_Client_readValueAttribute(cnP->client, rP->nodeId.nodeId, vP) == UA_STATUSCODE_GOOD) &&
         ((vP->type == &UA_TYPES[UA_TYPES_ARGUMENT]) || (UA_Variant_isEmpty(vP) == true));

    if (ok == false)
      UA_Variant_clear(vP);
  }

  UA_BrowseResult_clear(&refs);
  return ok;
}



// -----------------------------------------------------------------------------
//
// scalarToVariant - one JSON value of a call's input, as the argument's DataType; false: it does not fit
//
static bool scalarToVariant(CorNode* valueP, const UA_DataType* typeP, UA_Variant* vP)
{
  if (valueP->type == CorString)
  {
    UA_String s = UA_STRING(valueP->value.s);

    return (typeP == &UA_TYPES[UA_TYPES_STRING]) && (UA_Variant_setScalarCopy(vP, &s, typeP) == UA_STATUSCODE_GOOD);
  }

  if ((valueP->type == CorArray) || (valueP->type == CorObject))
    return false;

  //
  // Rendered alone - not its name, not its siblings
  //
  char     text[512];
  CorNode* nextP = valueP->next;
  char*    name  = valueP->name;
  bool     fits;

  valueP->next = NULL;
  valueP->name = NULL;

  fits = (corJsonFastRenderSize(valueP) < (int) sizeof(text));

  if (fits == true)
    corJsonFastRender(valueP, text);

  valueP->next = nextP;
  valueP->name = name;

  return (fits == true) && (jsonToVariant(text, typeP, vP) == true);
}



// -----------------------------------------------------------------------------
//
// argumentValue - one input argument from the JSON the execution input has for it: a scalar, or (an array
// argument, argumentIsArray) an array of scalars, as the argument's DataType; NULL: ok, else why not
//
static const char* argumentValue(CorNode* valueP, const UA_Argument* argP, UA_Variant* vP)
{
  static __thread char why[256];
  const UA_DataType*   typeP = UA_findDataType(&argP->dataType);

  if (typeP == NULL)
    return "a DataType this bridge does not convert to";

  if (argumentIsArray(argP) == false)
  {
    if (scalarToVariant(valueP, typeP, vP) == false)
    {
      snprintf(why, sizeof(why), "not a %s", typeP->typeName);
      return why;
    }

    return NULL;
  }

  if (valueP->type != CorArray)
  {
    snprintf(why, sizeof(why), "not an array of %s", typeP->typeName);
    return why;
  }

  size_t n = 0;

  for (CorNode* itemP = valueP->value.head; itemP != NULL; itemP = itemP->next)
    n++;

  void* array = UA_Array_new(n, typeP);

  if ((array == NULL) && (n > 0))
    return "out of memory";

  size_t ix = 0;

  for (CorNode* itemP = valueP->value.head; itemP != NULL; itemP = itemP->next, ix++)
  {
    UA_Variant item;

    UA_Variant_init(&item);

    if (scalarToVariant(itemP, typeP, &item) == false)
    {
      UA_Array_delete(array, n, typeP);
      snprintf(why, sizeof(why), "item %zu is not a %s", ix, typeP->typeName);
      return why;
    }

    memcpy((char*) array + ix * typeP->memSize, item.data, typeP->memSize);   // the item's members move over
    UA_free(item.data);
  }

  UA_Variant_setArray(vP, array, n, typeP);
  return NULL;
}



// -----------------------------------------------------------------------------
//
// CallContext - a Call sent, waiting for its answer: what the output is named with
//
typedef struct CallContext
{
  Op*         opP;
  UA_Variant  outArgs;                                // the method's OutputArguments (an empty variant: none)
} CallContext;



// -----------------------------------------------------------------------------
//
// callDone - the server's answer to a Call (on the client's thread, inside UA_Client_run_iterate - or inside
// UA_Client_disconnect / UA_Client_delete, every Call still waiting answered with its status)
//
static void callDone(UA_Client* clientP, void* userdata, UA_UInt32 requestId, UA_CallResponse* crP)
{
  OpcuaConn* cnP = (OpcuaConn*) UA_Client_getContext(clientP);

  (void) requestId;

  CallContext*  ccP = (CallContext*) userdata;
  Op*           opP = ccP->opP;
  UA_StatusCode sc  = crP->responseHeader.serviceResult;

  if ((sc == UA_STATUSCODE_GOOD) && (crP->resultsSize != 1))
    sc = UA_STATUSCODE_BADUNEXPECTEDERROR;

  if (sc != UA_STATUSCODE_GOOD)
  {
    callFailed(cnP, opP, "the server answered %s", UA_StatusCode_name(sc));
    UA_Variant_clear(&ccP->outArgs);
    free(ccP);
    return;
  }

  UA_CallMethodResult* rP = &crP->results[0];

  if (rP->statusCode != UA_STATUSCODE_GOOD)
  {
    //
    // The method's own failure - and which input arguments it did not take, when it says
    //
    char   bad[256] = "";
    size_t len      = 0;

    for (size_t ix = 0; ix < rP->inputArgumentResultsSize; ix++)
    {
      if ((rP->inputArgumentResults[ix] != UA_STATUSCODE_GOOD) && (len < sizeof(bad)))
        len += snprintf(&bad[len], sizeof(bad) - len, "%s argument %zu %s", (len == 0) ? " -" : ",", ix + 1, UA_StatusCode_name(rP->inputArgumentResults[ix]));
    }

    callFailed(cnP, opP, "the method answered %s%s", UA_StatusCode_name(rP->statusCode), bad);
    UA_Variant_clear(&ccP->outArgs);
    free(ccP);
    return;
  }

  //
  // The output: an object, each output argument by its name; no output arguments, no output
  //
  Buf                b    = { NULL, 0, 0, false };
  const UA_Argument* argV = (const UA_Argument*) ccP->outArgs.data;
  size_t             argN = (ccP->outArgs.type == &UA_TYPES[UA_TYPES_ARGUMENT]) ? ccP->outArgs.arrayLength : 0;

  if (rP->outputArgumentsSize > 0)
  {
    bufStr(&b, "{");

    for (size_t ix = 0; ix < rP->outputArgumentsSize; ix++)
    {
      if (ix > 0)
        bufStr(&b, ",");

      if ((ix < argN) && (argV[ix].name.length > 0))
        bufUaString(&b, &argV[ix].name);
      else
      {
        char name[32];

        snprintf(name, sizeof(name), "output%zu", ix + 1);
        bufJsonString(&b, name, strlen(name));
      }

      bufStr(&b, ":");
      variantJson(&b, &rP->outputArguments[ix]);
    }

    bufStr(&b, "}");
  }

  if (b.failed == true)
    callFailed(cnP, opP, "out of memory rendering the output");
  else
  {
    COR_V("opcua '%s': the Call of '%s' for execution '%s': %s", cnP->alias, opP->endpoint, opP->executionId, (b.s != NULL) ? b.s : "no output");

    if ((callFunc != NULL))
      callFunc(cnP->alias, opP->executionId, true, b.s, NULL);

    opFree(opP);
  }

  free(b.s);
  UA_Variant_clear(&ccP->outArgs);
  free(ccP);
}



// -----------------------------------------------------------------------------
//
// callInput - the execution input as the method's input arguments (inputV, argN of them): an object, a
// member per argument by its name, and none other; NULL: ok, else why not (in whyBuf)
//
static const char* callInput(const char* json, const UA_Argument* argV, size_t argN, UA_Variant* inputV, char* whyBuf, int whyBufLen)
{
  CorAlloc    ka;
  CorJson     cj;
  char        kaBuf[8 * 1024];
  CorNode*    inputP = NULL;
  char*       copy   = (json != NULL) ? strdup(json) : NULL;   // the parse writes into its text
  const char* why    = NULL;

  corAllocBufferInit(&ka, kaBuf, sizeof(kaBuf), 8 * 1024, NULL, "opcua call");
  corJsonCreate(&cj, &ka);

  if (copy != NULL)
    inputP = corJsonParse(&cj, copy);

  if ((json != NULL) && (copy == NULL))
    why = "out of memory";
  else if ((json != NULL) && (inputP == NULL))
    why = "the input is not JSON";
  else if ((inputP != NULL) && (inputP->type != CorObject) && (inputP->type != CorNull))
    why = "the input is not an object - a member per input argument";

  for (size_t ix = 0; (ix < argN) && (why == NULL); ix++)
  {
    char name[256];

    snprintf(name, sizeof(name), "%.*s", (int) argV[ix].name.length, (char*) argV[ix].name.data);

    CorNode* valueP = ((inputP != NULL) && (inputP->type == CorObject)) ? corTreeLookup(inputP, name) : NULL;

    if (valueP == NULL)
    {
      snprintf(whyBuf, whyBufLen, "the input has no '%s' - an input argument of the method", name);
      why = whyBuf;
      break;
    }

    const char* bad = argumentValue(valueP, &argV[ix], &inputV[ix]);

    if (bad != NULL)
    {
      snprintf(whyBuf, whyBufLen, "the input argument '%.100s': %.200s", name, bad);
      why = whyBuf;
    }
  }

  //
  // A member that is no input argument: a mistake the method would not see - refused, not ignored. The
  // entity's id and type are the broker's, in every input
  //
  CorNode* memberP = ((why == NULL) && (inputP != NULL) && (inputP->type == CorObject)) ? inputP->value.head : NULL;

  for (; memberP != NULL; memberP = memberP->next)
  {
    bool known = (strcmp(memberP->name, "id") == 0) || (strcmp(memberP->name, "type") == 0);

    for (size_t ix = 0; (ix < argN) && (known == false); ix++)
      known = (argV[ix].name.length == strlen(memberP->name)) && (memcmp(argV[ix].name.data, memberP->name, argV[ix].name.length) == 0);

    if (known == false)
    {
      snprintf(whyBuf, whyBufLen, "'%s' is no input argument of the method", memberP->name);
      why = whyBuf;
      break;
    }
  }

  corAllocBufferReset(&ka, false);
  free(copy);                                         // after the tree: its strings point into it
  return why;
}



// -----------------------------------------------------------------------------
//
// callRun - a Call, on the client's thread: the method's arguments read, the execution input converted to
// them, the Call sent - its answer arrives in callDone
//
static void callRun(OpcuaConn* cnP, Op* opP)
{
  if (cnP->connected == false)
  {
    callFailed(cnP, opP, "the OPC UA server cannot be reached");
    return;
  }

  UA_Variant inArgs;
  UA_Variant outArgs;

  if ((methodArguments(cnP, &opP->methodId, "InputArguments", &inArgs) == false) || (methodArguments(cnP, &opP->methodId, "OutputArguments", &outArgs) == false))
  {
    UA_Variant_clear(&inArgs);
    callFailed(cnP, opP, "the method's arguments could not be read");
    return;
  }

  const UA_Argument* argV   = (const UA_Argument*) inArgs.data;
  size_t             argN   = (inArgs.type == &UA_TYPES[UA_TYPES_ARGUMENT]) ? inArgs.arrayLength : 0;
  UA_Variant*        inputV = (argN > 0) ? (UA_Variant*) UA_Array_new(argN, &UA_TYPES[UA_TYPES_VARIANT]) : NULL;
  char               whyBuf[512];
  const char*        why    = ((argN > 0) && (inputV == NULL)) ? "out of memory" : callInput(opP->json, argV, argN, inputV, whyBuf, sizeof(whyBuf));

  UA_Variant_clear(&inArgs);

  CallContext* ccP = (why == NULL) ? (CallContext*) calloc(1, sizeof(CallContext)) : NULL;

  if ((why == NULL) && (ccP == NULL))
    why = "out of memory";

  if (why != NULL)
  {
    UA_Array_delete(inputV, argN, &UA_TYPES[UA_TYPES_VARIANT]);
    UA_Variant_clear(&outArgs);
    callFailed(cnP, opP, "%s", why);
    return;
  }

  ccP->opP     = opP;
  ccP->outArgs = outArgs;                             // moves over

  UA_StatusCode sc = UA_Client_call_async(cnP->client, opP->objectId, opP->methodId, argN, inputV, callDone, ccP, NULL);

  UA_Array_delete(inputV, argN, &UA_TYPES[UA_TYPES_VARIANT]);

  if (sc != UA_STATUSCODE_GOOD)
  {
    UA_Variant_clear(&ccP->outArgs);
    free(ccP);
    callFailed(cnP, opP, "the Call could not be sent (%s)", UA_StatusCode_name(sc));
  }
}



// -----------------------------------------------------------------------------
//
// nodeIdDecode - a NodeId of an opcua:// URL, percent-decoded and parsed; false: not one
//
static bool nodeIdDecode(const char* from, size_t len, UA_NodeId* idP)
{
  char   text[512];
  size_t n = 0;

  for (size_t ix = 0; ix < len; ix++)
  {
    if (n >= sizeof(text) - 1)
      return false;

    if (from[ix] == '%')
    {
      if (ix + 2 >= len)
        return false;

      char  hex[3] = { from[ix + 1], from[ix + 2], 0 };
      char* endP;
      long  c      = strtol(hex, &endP, 16);

      if ((isxdigit((unsigned char) hex[0]) == 0) || (*endP != 0) || (c == 0))         // strtol takes a sign, and spaces
        return false;

      text[n++] = (char) c;
      ix += 2;
    }
    else
      text[n++] = from[ix];
  }

  text[n] = 0;

  return (n > 0) && (UA_NodeId_parse(idP, UA_STRING(text)) == UA_STATUSCODE_GOOD);
}



// -----------------------------------------------------------------------------
//
// opcuaTransportCall -
//
int opcuaTransportCall(OpcuaConn* cnP, const char* url, const char* executionId, const char* inputJson)
{
  static const char prefix[] = "opcua://";

  if ((url == NULL) || (executionId == NULL) || (strncmp(url, prefix, sizeof(prefix) - 1) != 0))
    return BRIDGE_NOT_FOUND;

  const char* objectText = &url[sizeof(prefix) - 1];
  const char* slash      = strchr(objectText, '/');

  if ((slash == NULL) || (slash == objectText) || (slash[1] == 0))
    return BRIDGE_NOT_FOUND;

  UA_NodeId objectId;
  UA_NodeId methodId;

  if (nodeIdDecode(objectText, slash - objectText, &objectId) == false)
    return BRIDGE_NOT_FOUND;

  if (nodeIdDecode(&slash[1], strlen(&slash[1]), &methodId) == false)
  {
    UA_NodeId_clear(&objectId);
    return BRIDGE_NOT_FOUND;
  }

  Op* opP = opNew(OpCall, url);

  if (opP == NULL)
  {
    UA_NodeId_clear(&objectId);
    UA_NodeId_clear(&methodId);
    return BRIDGE_ERR;
  }

  opP->json        = (inputJson != NULL) ? strdup(inputJson) : NULL;
  opP->executionId = strdup(executionId);
  opP->objectId    = objectId;
  opP->methodId    = methodId;

  if ((opP->executionId == NULL) || ((inputJson != NULL) && (opP->json == NULL)))
  {
    opFree(opP);
    return BRIDGE_ERR;
  }

  pthread_mutex_lock(&cnP->mutex);

  opQueue(cnP, opP);

  pthread_mutex_unlock(&cnP->mutex);
  return BRIDGE_OK;
}



// -----------------------------------------------------------------------------
//
// opcuaTransportBridgeOf -
//
bool opcuaTransportBridgeOf(const char* url, char* aliasBuf, int aliasBufLen, char* restBuf, int restBufLen)
{
  static const char prefix[] = "opcua://";

  if ((url == NULL) || (strncmp(url, prefix, sizeof(prefix) - 1) != 0))
    return false;

  const char* first = &url[sizeof(prefix) - 1];
  const char* slash = strchr(first, '/');

  if ((slash == NULL) || (slash == first) || (memchr(first, '=', slash - first) != NULL) || ((slash - first) >= aliasBufLen))
    return false;                                     // a NodeId first: the plugin's own Bridge's

  memcpy(aliasBuf, first, slash - first);
  aliasBuf[slash - first] = 0;

  snprintf(restBuf, restBufLen, "%s%s", prefix, &slash[1]);
  return true;
}



// -----------------------------------------------------------------------------
//
// opcuaTransportCallFunc -
//
void opcuaTransportCallFunc(OpcuaCallFunc callF)
{
  callFunc = callF;
}



// -----------------------------------------------------------------------------
//
// writeQueue - a value, as the node's DataType (NULL: none a value converts to), for the client's thread to write
//
static int writeQueue(OpcuaConn* cnP, const char* endpoint, const char* json, const UA_DataType* typeP)
{
  UA_Variant value;

  UA_Variant_init(&value);

  if ((typeP == NULL) || (jsonToVariant(json, typeP, &value) == false))
    return BRIDGE_BAD_INPUT;

  Op* opP = opNew(OpWrite, endpoint);

  if (opP == NULL)
  {
    UA_Variant_clear(&value);
    return BRIDGE_ERR;
  }

  opP->value = value;                                 // the data moves over

  pthread_mutex_lock(&cnP->mutex);
  opQueue(cnP, opP);
  pthread_mutex_unlock(&cnP->mutex);
  return BRIDGE_OK;
}



// -----------------------------------------------------------------------------
//
// opcuaTransportSend -
//
int opcuaTransportSend(OpcuaConn* cnP, const char* endpoint, const char* json)
{
  pthread_mutex_lock(&cnP->mutex);

  Endpoint* eP = endpointFind(cnP, endpoint);

  if (eP == NULL)
  {
    //
    // A Variable of a model that writes back (an AssetChannel's attribute made from it)
    //
    ModelVar* mvP = modelVarFind(cnP, endpoint);

    if (mvP == NULL)
    {
      pthread_mutex_unlock(&cnP->mutex);
      return BRIDGE_NOT_FOUND;
    }

    const UA_DataType* typeP     = mvP->dataType;
    bool               writable  = mvP->writable;
    bool               connected = cnP->connected;

    pthread_mutex_unlock(&cnP->mutex);

    if (writable == false)
      return BRIDGE_UNSUPPORTED;                      // read-only at the server: nothing to send it with

    return (connected == true) ? writeQueue(cnP, endpoint, json, typeP) : BRIDGE_ERR;
  }

  if ((eP->kind == EndpointModel) || (eP->refused == true))
  {
    pthread_mutex_unlock(&cnP->mutex);
    return BRIDGE_BAD_INPUT;
  }

  if ((cnP->connected == false) || (eP->ready == false) || (eP->dataType == NULL))
  {
    pthread_mutex_unlock(&cnP->mutex);
    return BRIDGE_ERR;                                // not connected, or not read yet
  }

  const UA_DataType* typeP = eP->dataType;

  pthread_mutex_unlock(&cnP->mutex);

  return writeQueue(cnP, endpoint, json, typeP);
}



// -----------------------------------------------------------------------------
//
// opcuaTransportInventory -
//
int opcuaTransportInventory(OpcuaConn* cnP, const char* from, int depth, int timeoutMs, char** jsonP, char* errBuf, int errBufLen)
{
  *jsonP = NULL;

  if (isConnected(cnP) == false)
  {
    notConnected(cnP, errBuf, errBufLen);
    return BRIDGE_ERR;
  }

  InventoryReq* reqP = (InventoryReq*) calloc(1, sizeof(InventoryReq));
  Op*           opP  = opNew(OpInventory, NULL);

  if ((reqP == NULL) || (opP == NULL) || ((from != NULL) && ((reqP->from = strdup(from)) == NULL)))
  {
    if (reqP != NULL) free(reqP);
    if (opP != NULL)  opFree(opP);
    snprintf(errBuf, errBufLen, "out of memory");
    return BRIDGE_ERR;
  }

  reqP->depth = (depth < 0) ? 0 : ((depth > 5) ? 5 : depth);    // at most 5 levels at once: a tool asks again below
  reqP->r     = BRIDGE_ERR;
  pthread_cond_init(&reqP->cond, NULL);

  opP->invP = reqP;

  pthread_mutex_lock(&cnP->mutex);

  opQueue(cnP, opP);

  //
  // Waited for, up to timeoutMs - past it the request is left to the client's thread to free
  //
  struct timespec until;

  clock_gettime(CLOCK_REALTIME, &until);
  until.tv_sec  += timeoutMs / 1000;
  until.tv_nsec += (long) (timeoutMs % 1000) * 1000000;
  if (until.tv_nsec >= 1000000000)
  {
    until.tv_sec  += 1;
    until.tv_nsec -= 1000000000;
  }

  while ((reqP->done == false) && (pthread_cond_timedwait(&reqP->cond, &cnP->mutex, &until) == 0))
    ;

  if (reqP->done == false)
  {
    reqP->abandoned = true;
    pthread_mutex_unlock(&cnP->mutex);
    snprintf(errBuf, errBufLen, "the OPC UA server did not answer within %d ms", timeoutMs);
    return BRIDGE_ERR;
  }

  pthread_mutex_unlock(&cnP->mutex);

  int r = reqP->r;

  if (r == BRIDGE_OK)
    *jsonP = reqP->json;
  else
  {
    snprintf(errBuf, errBufLen, "%s", reqP->err);
    free(reqP->json);
  }

  free(reqP->from);
  pthread_cond_destroy(&reqP->cond);
  free(reqP);

  return r;
}



// -----------------------------------------------------------------------------
//
// opcuaTransportVersion -
//
const char* opcuaTransportVersion(void)
{
  static char version[64];

  snprintf(version, sizeof(version), "open62541 %d.%d.%d", UA_OPEN62541_VER_MAJOR, UA_OPEN62541_VER_MINOR, UA_OPEN62541_VER_PATCH);
  return version;
}
