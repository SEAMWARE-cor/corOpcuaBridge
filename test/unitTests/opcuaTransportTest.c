//
// FILE            opcuaTransportTest.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// Values, models, methods and the address space - between an OPC UA server of the test's own and the broker's side
//
#include <math.h>                                     // NAN, INFINITY
#include <stdint.h>                                   // INT64_MIN
#include <stdio.h>                                    // snprintf
#include <stdlib.h>                                   // free
#include <string.h>                                   // strstr, strcmp, memset
#include <time.h>                                     // nanosleep

#include "mocks.h"                                    // *Mock
#include "opcuaTest.h"                                // driver, server*, said, settled

#define T(name)  &UA_TYPES[UA_TYPES_ ## name]

#define AT       "1792231200000000000"                // 2026-10-17T10:00:00Z, as nanoseconds
#define ISO      "\"sourceTime\":\"2026-10-17T10:00:00.000Z\""



static int add(const char* endpoint, BridgeDirection direction)
{
  return driver.channelAdd(endpoint, BridgeChannelTopic, direction);
}

static bool await(const char* text)
{
  return testBrokerAwait(text, 5000);
}

static const char* inventoryOf(const char* from, int depth, int timeoutMs)
{
  static char text[16 * 1024];
  char*       json     = NULL;
  char        err[256] = "";
  int         r        = driver.inventory(from, depth, timeoutMs, &json, err, sizeof(err));

  if (r == BRIDGE_OK)
    snprintf(text, sizeof(text), "%s", json);
  else
    snprintf(text, sizeof(text), "%d %s", r, err);

  free(json);
  return text;
}

static void ended(void)
{
  driver.close();
  serverEnd();
}

static int count(const char* text, const char* of)
{
  int n = 0;

  for (const char* p = text; (p = strstr(p, of)) != NULL; p++)
    n++;
  return n;
}



// -----------------------------------------------------------------------------
//
// Variables
//
COR_TEST(aVariablesValueAndItsChanges)
{
  serverNew();
  doubleAdd(NULL, "Level", 1.5, false);
  opcuaTestStart();

  COR_CHECK_INT(add("ns=2;s=Level", BridgeDirectionIn), BRIDGE_OK);
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 1.5 " AT "\n"));
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Level 0 -\n"));

  double level = 2.25;

  variableSetAt("Level", T(DOUBLE), &level, UA_DateTime_fromUnixTime(1792231205) + 1234567);       // 100 ns units
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 2.25 1792231205123456700\n"));

  settled();
  COR_CHECK_INT(count(said(), "sampleIn"), 2);

  COR_CHECK_INT(add("ns=2;s=Level", BridgeDirectionIn), BRIDGE_BAD_INPUT);  // carried already
  COR_CHECK(strstr(said(), "ns=2;s=Level 1 the endpoint is carried already") != NULL);
  ended();
}



//
// Each DataType as JSON
//
COR_TEST(theValueOfEachDataType)
{
  UA_Boolean       b     = true;
  UA_SByte         sb    = -128;
  UA_Byte          by    = 255;
  UA_Int16         i16   = -32768;
  UA_UInt16        u16   = 65535;
  UA_Int32         i32   = -2147483647 - 1;
  UA_UInt32        u32   = 4294967295U;
  UA_Int64         i64   = INT64_MIN;
  UA_UInt64        u64   = UINT64_MAX;
  UA_Float         f     = 230.1f;
  UA_Float         f2    = 16777217.0f;
  UA_Float         third = 1.0f / 3;
  UA_Double        d     = 0.1;
  UA_Double        big   = 1e300;
  UA_Double        sum   = 0.1 + 0.2;
  UA_Double        nan   = NAN;
  UA_StatusCode    sc    = UA_STATUSCODE_BADINVALIDSTATE;
  UA_String        s     = UA_STRING("a \"b\" \\ \n\r\t\x01 \xC3\xA9");
  UA_LocalizedText lt    = UA_LOCALIZEDTEXT("en", "ready");
  UA_QualifiedName qn    = UA_QUALIFIEDNAME(2, "Mode");
  UA_DateTime      dt    = UA_DateTime_fromUnixTime(1792231200) + 1230000;
  UA_DateTime      max   = INT64_MAX;
  UA_DateTime      year1 = -504911232000000000;       // 1600 years before 1601
  UA_NodeId        id    = UA_NODEID_STRING(2, "Press\"17");
  UA_Guid          guid  = UA_GUID_NULL;
  UA_ByteString    bs    = UA_BYTESTRING("raw");
  UA_Int32         iV[3] = { 1, -2, 3 };
  UA_String        sV[2] = { UA_STRING("a"), UA_STRING("") };
  UA_Guid          gV[2] = { guid, guid };

  static char      xs[3001];
  static char      xsJson[3003];

  memset(xs, 'x', 3000);
  snprintf(xsJson, sizeof(xsJson), "\"%s\"", xs);
  UA_String        s2    = UA_STRING(xs);

  const struct { const char* id; const UA_DataType* typeP; const void* valueP; int n; const char* json; } v[] =
  {
    { "s2",  T(STRING),        &s2,    -1, xsJson },
    { "b",   T(BOOLEAN),       &b,     -1, "true" },
    { "sb",  T(SBYTE),         &sb,    -1, "-128" },
    { "by",  T(BYTE),          &by,    -1, "255" },
    { "i16", T(INT16),         &i16,   -1, "-32768" },
    { "u16", T(UINT16),        &u16,   -1, "65535" },
    { "i32", T(INT32),         &i32,   -1, "-2147483648" },
    { "u32", T(UINT32),        &u32,   -1, "4294967295" },
    { "i64", T(INT64),         &i64,   -1, "-9223372036854775808" },
    { "u64", T(UINT64),        &u64,   -1, "18446744073709551615" },
    { "f",   T(FLOAT),         &f,     -1, "230.1" },
    { "f2",  T(FLOAT),         &f2,    -1, "16777216" },
    { "f3",  T(FLOAT),         &third, -1, "0.33333334" },
    { "d",   T(DOUBLE),        &d,     -1, "0.1" },
    { "d2",  T(DOUBLE),        &big,   -1, "1e+300" },
    { "d3",  T(DOUBLE),        &sum,   -1, "0.30000000000000004" },
    { "nan", T(DOUBLE),        &nan,   -1, "null" },
    { "sc",  T(STATUSCODE),    &sc,    -1, "2158952448" },                  // 0x80AF0000
    { "s",   T(STRING),        &s,     -1, "\"a \\\"b\\\" \\\\ \\n\\r\\t\\u0001 \xC3\xA9\"" },
    { "lt",  T(LOCALIZEDTEXT), &lt,    -1, "\"ready\"" },
    { "qn",  T(QUALIFIEDNAME), &qn,    -1, "\"Mode\"" },
    { "dt",  T(DATETIME),      &dt,    -1, "\"2026-10-17T10:00:00.123Z\"" },
    { "dt2", T(DATETIME),      &max,   -1, "null" },                        // year 30828: ISO 8601 has none such
    { "dt3", T(DATETIME),      &year1, -1, "\"0001-01-01T00:00:00.000Z\"" },
    { "id",  T(NODEID),        &id,    -1, "\"ns=2;s=Press\\\"17\"" },
    { "g",   T(GUID),          &guid,  -1, "null" },                        // no JSON form here
    { "bs",  T(BYTESTRING),    &bs,    -1, "null" },
    { "iV",  T(INT32),         iV,      3, "[1,-2,3]" },
    { "sV",  T(STRING),        sV,      2, "[\"a\",\"\"]" },
    { "gV",  T(GUID),          gV,      2, "[null,null]" },
    { "eV",  T(INT32),         UA_EMPTY_ARRAY_SENTINEL, 0, "[]" }
  };
  const int vs = sizeof(v) / sizeof(v[0]);

  serverNew();
  for (int ix = 0; ix < vs; ix++)
    variableAdd(NULL, v[ix].id, v[ix].typeP, v[ix].valueP, v[ix].n, false);
  opcuaTestStart();

  for (int ix = 0; ix < vs; ix++)
  {
    char endpoint[64];
    char line[3200];

    snprintf(endpoint, sizeof(endpoint), "ns=2;s=%s", v[ix].id);
    snprintf(line, sizeof(line), "sampleIn opcua %s %s " AT "\n", endpoint, v[ix].json);
    COR_CHECK_INT(add(endpoint, BridgeDirectionIn), BRIDGE_OK);

    if (await(line) == false)
      COR_CHECK_STR(said(), line);
    testBrokerForget();
  }

  ended();
}



//
// A SourceTimestamp that no nanoseconds since 1970 are ("no time", DateTime.MaxValue, year 1): the time is the broker's
//
COR_TEST(aSourceTimestampOutOfRange)
{
  double value = 1;

  serverNew();
  doubleAdd(NULL, "Level", 0, false);
  opcuaTestStart();
  add("ns=2;s=Level", BridgeDirectionIn);
  COR_CHECK(await("ns=2;s=Level 0 " AT "\n"));

  variableSetAt("Level", T(DOUBLE), &value, INT64_MAX);
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 1 0\n"));
  value = 2;
  variableSetAt("Level", T(DOUBLE), &value, INT64_MIN);
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 2 0\n"));
  value = 3;
  variableSetAt("Level", T(DOUBLE), &value, 0);
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 3 0\n"));
  ended();
}



//
// A value written, as the node's DataType: serverValue is open62541's JSON of it (an Int64 is a string there)
//
COR_TEST(aWriteToEachDataType)
{
  static const struct { const char* id; int type; const char* json; const char* value; } v[] =
  {
    { "b",   UA_TYPES_BOOLEAN, "true",                    "true" },
    { "b",   UA_TYPES_BOOLEAN, " false",                  "false" },
    { "b",   UA_TYPES_BOOLEAN, "1",                       NULL },
    { "b",   UA_TYPES_BOOLEAN, "\"true\"",                NULL },
    { "sb",  UA_TYPES_SBYTE,   "-128",                    "-128" },
    { "sb",  UA_TYPES_SBYTE,   "127",                     "127" },
    { "sb",  UA_TYPES_SBYTE,   "128",                     NULL },
    { "sb",  UA_TYPES_SBYTE,   "-129",                    NULL },
    { "by",  UA_TYPES_BYTE,    "255",                     "255" },
    { "by",  UA_TYPES_BYTE,    "256",                     NULL },
    { "by",  UA_TYPES_BYTE,    "-1",                      NULL },
    { "i16", UA_TYPES_INT16,   "-32768",                  "-32768" },
    { "i16", UA_TYPES_INT16,   "32768",                   NULL },
    { "u16", UA_TYPES_UINT16,  "65535",                   "65535" },
    { "u16", UA_TYPES_UINT16,  "65536",                   NULL },
    { "i32", UA_TYPES_INT32,   "-2147483648",             "-2147483648" },
    { "i32", UA_TYPES_INT32,   "2147483648",              NULL },
    { "i32", UA_TYPES_INT32,   "7.0",                     "7" },
    { "i32", UA_TYPES_INT32,   "2e3",                     "2000" },
    { "i32", UA_TYPES_INT32,   "7.5",                     NULL },
    { "i32", UA_TYPES_INT32,   "\"7\"",                   NULL },
    { "i32", UA_TYPES_INT32,   "null",                    NULL },
    { "i32", UA_TYPES_INT32,   "[7]",                     NULL },
    { "i32", UA_TYPES_INT32,   "{}",                      NULL },
    { "u32", UA_TYPES_UINT32,  "4294967295",              "4294967295" },
    { "u32", UA_TYPES_UINT32,  "4294967296",              NULL },
    { "i64", UA_TYPES_INT64,   "9007199254740993",        "\"9007199254740993\"" },                     // 2^53 + 1: no double
    { "i64", UA_TYPES_INT64,   "9223372036854775807",     "\"9223372036854775807\"" },
    { "i64", UA_TYPES_INT64,   "-9223372036854775808",    "\"-9223372036854775808\"" },
    { "i64", UA_TYPES_INT64,   "9223372036854775808",     NULL },
    { "i64", UA_TYPES_INT64,   "1e30",                    NULL },
    { "i64", UA_TYPES_INT64,   "2e3",                     "\"2000\"" },
    { "u64", UA_TYPES_UINT64,  "18446744073709551615",    "\"18446744073709551615\"" },
    { "u64", UA_TYPES_UINT64,  "18446744073709551616",    NULL },
    { "u64", UA_TYPES_UINT64,  "-1",                      NULL },
    { "u64", UA_TYPES_UINT64,  "1e30",                    NULL },
    { "u64", UA_TYPES_UINT64,  "1e19",                    "\"10000000000000000000\"" },
    { "f",   UA_TYPES_FLOAT,   "0.5",                     "0.5" },
    { "f",   UA_TYPES_FLOAT,   "1e300",                   NULL },                                        // it would be infinite
    { "d",   UA_TYPES_DOUBLE,  "-0.25 ",                  "-0.25" },
    { "d",   UA_TYPES_DOUBLE,  "1e999",                   NULL },
    { "d",   UA_TYPES_DOUBLE,  "\"hot\"",                 NULL },
    { "s",   UA_TYPES_STRING,  "\"Tank one\"",            "\"Tank one\"" },
    { "s",   UA_TYPES_STRING,  "\"\"",                    "\"\"" },
    { "s",   UA_TYPES_STRING,  "\"a \\\"b\\\"\\n\\u00e9\"", "\"a \\\"b\\\"\\n\xC3\xA9\"" },
    { "s",   UA_TYPES_STRING,  "5",                       NULL },
    { "s",   UA_TYPES_STRING,  "[\"a\"]",                 NULL },
    { "dt",  UA_TYPES_DATETIME, "\"2026-10-17T10:00:00Z\"", NULL }                                       // not one that is converted
  };
  static const char* id[] = { "b", "sb", "by", "i16", "u16", "i32", "u32", "i64", "u64", "f", "d", "s", "dt" };
  char               zero[64];

  memset(zero, 0, sizeof(zero));                      // 0, false, no string
  serverNew();
  for (unsigned int ix = 0; ix < sizeof(id) / sizeof(id[0]); ix++)
  {
    unsigned int jx = 0;
    while (strcmp(v[jx].id, id[ix]) != 0)
      jx++;
    variableAdd(NULL, id[ix], &UA_TYPES[v[jx].type], zero, -1, true);
  }

  opcuaTestStart();
  for (unsigned int ix = 0; ix < sizeof(id) / sizeof(id[0]); ix++)
  {
    char text[64];

    snprintf(text, sizeof(text), "ns=2;s=%s", id[ix]);
    COR_CHECK_INT(add(text, BridgeDirectionBoth), BRIDGE_OK);
    snprintf(text, sizeof(text), "channelStatusIn opcua ns=2;s=%s 0 -\n", id[ix]);
    COR_CHECK(await(text));
  }

  for (unsigned int ix = 0; ix < sizeof(v) / sizeof(v[0]); ix++)
  {
    char endpoint[64];

    snprintf(endpoint, sizeof(endpoint), "ns=2;s=%s", v[ix].id);

    int r = driver.publish(endpoint, v[ix].json);

    if (r != ((v[ix].value != NULL) ? BRIDGE_OK : BRIDGE_BAD_INPUT))
      COR_CHECK_STR(v[ix].json, "another answer");
    else if (r == BRIDGE_OK)
    {
      if (serverAwaitWrite(v[ix].id, v[ix].value) == false)
        COR_CHECK_STR(serverWrites(), v[ix].value);
    }
  }

  ended();
}



COR_TEST(theEchoOfAWriteIsNoSample)
{
  serverNew();
  doubleAdd(NULL, "Setpoint", 0, true);
  opcuaTestStart();
  add("ns=2;s=Setpoint", BridgeDirectionBoth);
  COR_CHECK(await("ns=2;s=Setpoint 0 " AT "\n"));
  settled();
  testBrokerForget();

  COR_CHECK_INT(driver.publish("ns=2;s=Setpoint", "70.0"), BRIDGE_OK);
  COR_CHECK(serverAwaitWrite("Setpoint", "70.0") || serverAwaitWrite("Setpoint", "70"));
  settled();
  COR_CHECK_STR(said(), "");

  doubleSet("Setpoint", 71);                          // the server's own
  COR_CHECK(await("ns=2;s=Setpoint 71 " AT "\n"));
  doubleSet("Setpoint", 70);
  COR_CHECK(await("ns=2;s=Setpoint 70 " AT "\n"));

  //
  // 70 written where 70 is: the server has no change to report. The next 70 is a change of the server's own
  //
  settled();
  testBrokerForget();
  COR_CHECK_INT(driver.publish("ns=2;s=Setpoint", "70"), BRIDGE_OK);
  settled();
  COR_CHECK_INT(count(serverWrites(), "Setpoint "), 2);
  doubleSet("Setpoint", 80);
  COR_CHECK(await("ns=2;s=Setpoint 80 " AT "\n"));
  doubleSet("Setpoint", 70);
  COR_CHECK(testBrokerAwait("ns=2;s=Setpoint 70 " AT "\n", 1000));
  ended();
}



COR_TEST(endpointsThatCannotBeCarried)
{
  serverNew();
  UA_MethodAttributes attr = UA_MethodAttributes_default;
  UA_Server_addMethodNode(server, nodeId("Start"), nodeId(NULL), UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT), UA_QUALIFIEDNAME(2, "Start"), attr, NULL, 0, NULL, 0, NULL, NULL, NULL);
  doubleAdd(NULL, "Level", 1.5, false);
  opcuaTestStart();

  COR_CHECK_INT(add("Level", BridgeDirectionIn), BRIDGE_BAD_INPUT);
  COR_CHECK_STR(said(), "channelStatusIn opcua Level 1 not an OPC UA NodeId (ns=<namespace>;i=<number>, ns=<namespace>;s=<string>, ...)\n");
  testBrokerForget();

  COR_CHECK_INT(add("ns=2;s=Nope", BridgeDirectionBoth), BRIDGE_OK);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Nope 1 the OPC UA server has no node 'ns=2;s=Nope' (BadNodeIdUnknown)\n"));
  COR_CHECK_INT(driver.publish("ns=2;s=Nope", "1"), BRIDGE_BAD_INPUT);

  COR_CHECK_INT(add("ns=2;s=Start", BridgeDirectionIn), BRIDGE_OK);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Start 1 'ns=2;s=Start' is neither a Variable (a value) nor an Object (a model)\n"));

  COR_CHECK_INT(driver.publish("ns=2;s=Level", "1"), BRIDGE_NOT_FOUND);
  ended();
}



static UA_AttributeId failingAttribute;

static UA_StatusCode readTimesOut(UA_Client* cP, const UA_NodeId* idP, UA_AttributeId a, void* outP, const UA_DataType* t)
{
  if ((a == failingAttribute) && ((idP->namespaceIndex == 2) || (a == UA_ATTRIBUTEID_VALUE)))
    return UA_STATUSCODE_BADTIMEOUT;

  return __real___UA_Client_readAttribute(cP, idP, a, outP, t);
}

static UA_MonitoredItemCreateResult noItem(UA_Client* cP, UA_UInt32 sub, UA_TimestampsToReturn ts, const ItemRequest item, void* ctx, ItemCallback cb, ItemGone gone)
{
  UA_MonitoredItemCreateResult result;

  (void) cP;
  (void) sub;
  (void) ts;
  (void) item;
  (void) ctx;
  (void) cb;
  (void) gone;
  UA_MonitoredItemCreateResult_init(&result);
  result.statusCode = UA_STATUSCODE_BADTOOMANYMONITOREDITEMS;
  return result;
}

//
// Not carried, and the broker told why - and it is not that the node is not there
//
COR_TEST(aServerThatDoesNotDoIt)
{
  serverNew();
  doubleAdd(NULL, "Level", 1.5, true);
  objectAdd(NULL, "Press", 0, NULL);
  opcuaTestStart();

  __UA_Client_readAttributeMock = readTimesOut;

  failingAttribute = UA_ATTRIBUTEID_NODECLASS;
  add("ns=2;s=Level", BridgeDirectionBoth);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Level 1 the OPC UA server did not answer the read of 'ns=2;s=Level' (BadTimeout)\n"));
  COR_CHECK_INT(driver.publish("ns=2;s=Level", "1"), BRIDGE_ERR);           // it may be, later
  driver.channelDel("ns=2;s=Level");

  failingAttribute = UA_ATTRIBUTEID_BROWSENAME;
  add("ns=2;s=Press", BridgeDirectionIn);
  COR_CHECK(testBrokerAwait("channelStatusIn opcua ns=2;s=Press 1 the model under 'ns=2;s=Press' could not be read\n", 1000));

  failingAttribute = UA_ATTRIBUTEID_DATATYPE;         // its value is carried; what a write would be is not known
  add("ns=2;s=Level", BridgeDirectionBoth);
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 1.5 " AT "\n"));
  COR_CHECK_INT(driver.publish("ns=2;s=Level", "1"), BRIDGE_ERR);
  driver.channelDel("ns=2;s=Level");
  settled();
  testBrokerForget();
  __UA_Client_readAttributeMock = NULL;

  UA_Client_MonitoredItems_createDataChangeMock = noItem;
  add("ns=2;s=Level", BridgeDirectionBoth);
  COR_CHECK(testBrokerAwait("channelStatusIn opcua ns=2;s=Level 1 the OPC UA server does not monitor 'ns=2;s=Level' (BadTooManyMonitoredItems)\n", 1000));
  UA_Client_MonitoredItems_createDataChangeMock = NULL;
  ended();
}



static UA_StatusCode writeRefused(UA_Client* cP, const UA_NodeId* idP, UA_AttributeId a, const void* inP, const UA_DataType* t)
{
  (void) cP;
  (void) idP;
  (void) a;
  (void) inP;
  (void) t;
  return UA_STATUSCODE_BADNOTWRITABLE;
}

COR_TEST(aWriteTheServerRefuses)
{
  serverNew();
  doubleAdd(NULL, "Setpoint", 1, true);
  objectAdd(NULL, "Press", 0, NULL);
  doubleAdd("Press", "Speed", 1, true);
  opcuaTestStart();
  add("ns=2;s=Setpoint", BridgeDirectionBoth);
  add("ns=2;s=Press", BridgeDirectionBoth);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));
  settled();
  testBrokerForget();

  __UA_Client_writeAttributeMock = writeRefused;
  COR_CHECK_INT(driver.publish("ns=2;s=Setpoint", "5"), BRIDGE_OK);
  COR_CHECK_INT(driver.publish("ns=2;s=Speed", "5"), BRIDGE_OK);
  settled();
  __UA_Client_writeAttributeMock = NULL;
  COR_CHECK_STR(serverWrites(), "");

  doubleSet("Setpoint", 5);                           // no echo of a write that was not
  COR_CHECK(await("sampleIn opcua ns=2;s=Setpoint 5 " AT "\n"));
  doubleSet("Speed", 5);
  COR_CHECK(await("{\"id\":\"ns=2;s=Speed\",\"value\":5," ISO "}"));
  ended();
}



COR_TEST(anEndpointDeletedAndAddedAgain)
{
  serverNew();
  doubleAdd(NULL, "Level", 1.5, true);
  objectAdd(NULL, "Press", 0, NULL);
  doubleAdd("Press", "Speed", 1, true);
  objectAdd(NULL, "Other", 0, NULL);
  doubleAdd("Other", "Flow", 1, true);
  opcuaTestStart();

  add("ns=2;s=Other", BridgeDirectionBoth);
  add("ns=2;s=Level", BridgeDirectionBoth);
  add("ns=2;s=Press", BridgeDirectionBoth);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));
  settled();
  testBrokerForget();

  COR_CHECK_INT(driver.channelDel("ns=2;s=Level"), BRIDGE_OK);
  COR_CHECK_INT(driver.channelDel("ns=2;s=Level"), BRIDGE_NOT_FOUND);
  COR_CHECK_INT(driver.channelDel("ns=2;s=Press"), BRIDGE_OK);
  COR_CHECK_INT(driver.publish("ns=2;s=Level", "1"), BRIDGE_NOT_FOUND);
  settled();
  COR_CHECK_INT(driver.publish("ns=2;s=Speed", "1"), BRIDGE_NOT_FOUND);
  doubleSet("Level", 2);
  doubleSet("Speed", 2);
  settled();
  COR_CHECK_STR(said(), "");

  add("ns=2;s=Level", BridgeDirectionBoth);
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 2 " AT "\n"));
  driver.channelDel("ns=2;s=Level");                  // and again at once: the new one is another
  add("ns=2;s=Level", BridgeDirectionBoth);
  settled();
  doubleSet("Level", 3);
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 3 " AT "\n"));

  COR_CHECK_INT(driver.publish("ns=2;s=Flow", "4"), BRIDGE_OK);             // the other model's still
  COR_CHECK(serverAwaitWrite("Flow", "4") || serverAwaitWrite("Flow", "4.0"));
  ended();
}



// -----------------------------------------------------------------------------
//
// Models
//
static UA_StatusCode nothing(UA_Server* serverP, const UA_NodeId* sessionId, void* sessionHandle, const UA_NodeId* methodId, void* methodContext, const UA_NodeId* objectId,
                             void* objectContext, size_t inputSize, const UA_Variant* input, size_t outputSize, UA_Variant* output)
{
  (void) serverP;
  (void) sessionId;
  (void) sessionHandle;
  (void) methodId;
  (void) methodContext;
  (void) objectId;
  (void) objectContext;
  (void) inputSize;
  (void) input;
  (void) outputSize;
  (void) output;
  return UA_STATUSCODE_GOOD;
}

static UA_Argument argument(const char* name, const UA_DataType* typeP, UA_Int32 rank)
{
  UA_Argument a;

  UA_Argument_init(&a);
  a.name      = UA_STRING((char*) name);
  a.dataType  = typeP->typeId;
  a.valueRank = rank;
  return a;
}

static void methodAdd(const char* parent, const char* id, UA_MethodCallback callback, int ins, const UA_Argument* inV, int outs, const UA_Argument* outV)
{
  UA_MethodAttributes attr = UA_MethodAttributes_default;

  attr.executable     = true;
  attr.userExecutable = true;
  COR_CHECK_INT(UA_Server_addMethodNode(server, nodeId(id), nodeId(parent), UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT), UA_QUALIFIEDNAME(2, (char*) id), attr,
                                        callback, ins, inV, outs, outV, NULL, NULL), UA_STATUSCODE_GOOD);
}

static void unitAdd(const char* parent, const char* id, int unitId)
{
  UA_EUInformation      eu;
  UA_VariableAttributes attr = UA_VariableAttributes_default;

  UA_EUInformation_init(&eu);
  eu.unitId = unitId;
  UA_Variant_setScalar(&attr.value, &eu, T(EUINFORMATION));
  attr.dataType = UA_TYPES[UA_TYPES_EUINFORMATION].typeId;
  UA_Server_addVariableNode(server, nodeId(id), nodeId(parent), UA_NODEID_NUMERIC(0, UA_NS0ID_HASPROPERTY), UA_QUALIFIEDNAME(0, "EngineeringUnits"),
                            UA_NODEID_NUMERIC(0, UA_NS0ID_PROPERTYTYPE), attr, NULL, NULL);
}

static void referenceAdd(const char* from, UA_UInt32 type, UA_NodeId to)
{
  UA_ExpandedNodeId x = { to, UA_STRING_NULL, 0 };

  COR_CHECK_INT(UA_Server_addReference(server, nodeId(from), UA_NODEID_NUMERIC(0, type), x, true), UA_STATUSCODE_GOOD);
}

static void pressAdd(void)
{
  UA_Boolean  running = true;
  UA_Argument in[2]   = { argument("speed", T(DOUBLE), -1), argument("lines", T(STRING), 1) };
  UA_Argument out[1]  = { argument("previous", T(FLOAT), -1) };

  typeAdd("PressType");
  objectAdd(NULL, "Dictionary", 0, "folder");
  objectAdd("Dictionary", "0173-1#01-AKJ975#017", 0, NULL);
  UA_ObjectAttributes attr = UA_ObjectAttributes_default;
  UA_Server_addObjectNode(server, UA_NODEID_NUMERIC(2, 77), nodeId("Dictionary"), UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES), UA_QUALIFIEDNAME(2, "N"),
                          UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE), attr, NULL, NULL);

  objectAdd(NULL, "Press", 0, "PressType");
  referenceAdd("Press", UA_NS0ID_HASDICTIONARYENTRY, nodeId("0173-1#01-AKJ975#017"));
  referenceAdd("Press", UA_NS0ID_HASDICTIONARYENTRY, UA_NODEID_NUMERIC(2, 77));
  objectAdd("Press", "Hydraulics", 0, "folder");
  doubleAdd("Hydraulics", "Pressure", 212.5, true);
  unitAdd("Pressure", "Pressure.Unit", ('B' << 16) | ('A' << 8) | 'R');
  objectAdd("Press", "Unit/1", UA_NS0ID_HASCOMPONENT, NULL);
  variableAdd("Unit/1", "Running", T(BOOLEAN), &running, -1, false);
  referenceAdd("Unit/1", UA_NS0ID_HASEFFECT, nodeId("Press"));
  referenceAdd("Unit/1", UA_NS0ID_ORGANIZES, nodeId("Press"));              // a cycle
  methodAdd("Unit/1", "Set", nothing, 2, in, 1, out);
}

static const char pressModel[] =
  "{\"model\":{\"node\":\"object\",\"id\":\"ns=2;s=Press\",\"name\":\"Press\",\"typeName\":\"PressType\",\"typeDefinition\":\"ns=2;s=PressType\","
  "\"semanticIds\":[\"0173-1#01-AKJ975#017\",\"ns=2;i=77\"],"
  "\"children\":["
    "{\"node\":\"folder\",\"id\":\"ns=2;s=Hydraulics\",\"name\":\"Hydraulics\",\"typeName\":\"FolderType\",\"typeDefinition\":\"i=61\",\"children\":["
      "{\"node\":\"variable\",\"id\":\"ns=2;s=Pressure\",\"name\":\"Pressure\",\"typeName\":\"BaseDataVariableType\",\"typeDefinition\":\"i=63\",\"value\":212.5," ISO ",\"unit\":\"BAR\"}]},"
    "{\"node\":\"object\",\"id\":\"ns=2;s=Unit/1\",\"name\":\"Unit/1\",\"typeName\":\"BaseObjectType\",\"typeDefinition\":\"i=58\",\"children\":["
      "{\"node\":\"variable\",\"id\":\"ns=2;s=Running\",\"name\":\"Running\",\"typeName\":\"BaseDataVariableType\",\"typeDefinition\":\"i=63\",\"value\":true," ISO "},"
      "{\"node\":\"method\",\"id\":\"ns=2;s=Set\",\"name\":\"Set\","
        "\"input\":[{\"name\":\"speed\",\"valueType\":\"xs:double\"},{\"name\":\"lines\",\"valueType\":\"xs:string\",\"array\":true}],"
        "\"output\":[{\"name\":\"previous\",\"valueType\":\"xs:float\"}],\"endpoint\":\"opcua://ns=2;s=Unit%2F1/ns=2;s=Set\"}],"
      "\"references\":[{\"type\":\"HasEffect\",\"target\":\"ns=2;s=Press\"}]}]}}";

COR_TEST(aModelAndItsChanges)
{
  char line[4096];

  serverNew();
  pressAdd();
  opcuaTestStart();
  add("ns=2;s=Press", BridgeDirectionBoth);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));
  snprintf(line, sizeof(line), "sampleIn opcua ns=2;s=Press %s 0\nchannelStatusIn opcua ns=2;s=Press 0 -\n", pressModel);
  settled();
  COR_CHECK_STR(said(), line);                        // and no value: they are the model's
  testBrokerForget();

  double odd = 213;                                   // a time ISO 8601 does not have: none
  variableSetAt("Pressure", T(DOUBLE), &odd, INT64_MAX);
  COR_CHECK(await("sampleIn opcua ns=2;s=Press {\"values\":[{\"id\":\"ns=2;s=Pressure\",\"value\":213}]} 0\n"));
  testBrokerForget();

  doubleSet("Pressure", 214);
  COR_CHECK(await("sampleIn opcua ns=2;s=Press {\"values\":[{\"id\":\"ns=2;s=Pressure\",\"value\":214," ISO "}]} 0\n"));

  //
  // Write-back
  //
  COR_CHECK_INT(driver.publish("ns=2;s=Pressure", "215.5"), BRIDGE_OK);
  COR_CHECK(serverAwaitWrite("Pressure", "215.5"));
  COR_CHECK_INT(driver.publish("ns=2;s=Pressure", "\"hot\""), BRIDGE_BAD_INPUT);
  COR_CHECK_INT(driver.publish("ns=2;s=Running", "false"), BRIDGE_UNSUPPORTED);                          // the server does not let it be written
  COR_CHECK_INT(driver.publish("ns=2;s=Press", "1"), BRIDGE_BAD_INPUT);     // a model
  COR_CHECK_INT(driver.publish("ns=2;s=Unit/1", "1"), BRIDGE_NOT_FOUND);
  settled();
  COR_CHECK_INT(count(said(), "sampleIn"), 1);        // no echo

  //
  // The value it has, written: the next change to it is the server's own
  //
  testBrokerForget();
  COR_CHECK_INT(driver.publish("ns=2;s=Pressure", "215.5"), BRIDGE_OK);
  settled();
  COR_CHECK_INT(count(serverWrites(), "Pressure "), 2);
  doubleSet("Pressure", 216);
  COR_CHECK(await("{\"id\":\"ns=2;s=Pressure\",\"value\":216," ISO "}"));
  doubleSet("Pressure", 215.5);
  COR_CHECK(testBrokerAwait("{\"id\":\"ns=2;s=Pressure\",\"value\":215.5," ISO "}", 1000));
  ended();
}



//
// A client writes as soon as the entities are there: the value the Variable had is reported after the Write - as old as the
// model, no sample - and the Write's echo after it
//
static ItemCallback pressureCb;
static UA_DataValue pressureFirst;
static int          pressureCalls = 0;

static void firstOneLate(UA_Client* cP, UA_UInt32 sub, void* subCtx, UA_UInt32 item, void* ctx, UA_DataValue* valueP)
{
  if (pressureCalls++ == 0)
    UA_DataValue_copy(valueP, &pressureFirst);
  else
  {
    if (pressureCalls == 2)
      pressureCb(cP, sub, subCtx, item, ctx, &pressureFirst);
    pressureCb(cP, sub, subCtx, item, ctx, valueP);
  }
}

static UA_MonitoredItemCreateResult pressureLate(UA_Client* cP, UA_UInt32 sub, UA_TimestampsToReturn ts, const ItemRequest item, void* ctx, ItemCallback cb, ItemGone gone)
{
  UA_NodeId pressure = nodeId("Pressure");

  if (UA_NodeId_equal(&item.itemToMonitor.nodeId, &pressure) == true)
  {
    pressureCb = cb;
    cb         = firstOneLate;
  }

  return __real_UA_Client_MonitoredItems_createDataChange(cP, sub, ts, item, ctx, cb, gone);
}

COR_TEST(aWriteAsSoonAsTheModelIsThere)
{
  serverNew();
  pressAdd();
  opcuaTestStart();
  UA_Client_MonitoredItems_createDataChangeMock = pressureLate;
  add("ns=2;s=Press", BridgeDirectionBoth);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));
  UA_Client_MonitoredItems_createDataChangeMock = NULL;
  settled();
  COR_CHECK_INT(driver.publish("ns=2;s=Pressure", "220"), BRIDGE_OK);
  COR_CHECK(serverAwaitWrite("Pressure", "220") || serverAwaitWrite("Pressure", "220.0"));
  settled();
  COR_CHECK_INT(pressureCalls, 2);
  COR_CHECK_INT(count(said(), "sampleIn"), 1);        // the model
  COR_CHECK(strstr(said(), "{\"values\":") == NULL);
  UA_DataValue_clear(&pressureFirst);
  ended();
}



COR_TEST(aModelThatDoesNotWriteBack)
{
  serverNew();
  pressAdd();
  opcuaTestStart();
  add("ns=2;s=Press", BridgeDirectionIn);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));
  COR_CHECK_INT(driver.publish("ns=2;s=Pressure", "1"), BRIDGE_NOT_FOUND);
  ended();
}



//
// A Variable of two models is written once, whichever of them has it
//
COR_TEST(aVariableOfTwoModels)
{
  serverNew();
  objectAdd(NULL, "A", 0, NULL);
  objectAdd(NULL, "B", 0, NULL);
  doubleAdd("A", "Shared", 1, true);
  referenceAdd("B", UA_NS0ID_HASCOMPONENT, nodeId("Shared"));
  opcuaTestStart();
  add("ns=2;s=A", BridgeDirectionBoth);
  add("ns=2;s=B", BridgeDirectionBoth);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=B 0 -\n"));
  COR_CHECK_INT(driver.publish("ns=2;s=Shared", "2"), BRIDGE_OK);
  settled();
  COR_CHECK_INT(count(serverWrites(), "Shared"), 1);
  ended();
}



//
// The unit: EUInformation.unitId, a UN/CEFACT common code's characters (Part 8, 5.6.3) - and what is none
//
COR_TEST(unitsThatAreNoCode)
{
  static const struct { const char* id; int unitId; const char* unit; } v[] =
  {
    { "cel",   0x43454C, "\"unit\":\"CEL\"" },
    { "a97",   0x413937, "\"unit\":\"A97\"" },
    { "c62",   0x433632, "\"unit\":\"C62\"" },
    { "mm",    0x4D4D54, "\"unit\":\"MMT\"" },
    { "two",   0x5631,   "\"unit\":\"V1\"" },         // a code of two
    { "none",  -1,       NULL },                      // "no unit" (Part 8)
    { "zero",  0,        NULL },
    { "own",   7,        NULL },                      // a vendor's numbering
    { "own2",  1001,     NULL },
    { "wide",  0xFF43454C - 0xF0000000, NULL },
    { "utf",   0xC38041, NULL },
    { "gap",   0x430045, NULL }
  };

  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  for (unsigned int ix = 0; ix < sizeof(v) / sizeof(v[0]); ix++)
  {
    char unit[32];

    snprintf(unit, sizeof(unit), "%s.unit", v[ix].id);
    doubleAdd("Press", v[ix].id, 1, false);
    unitAdd(v[ix].id, unit, v[ix].unitId);
  }

  doubleAdd("Press", "text", 1, false);
  UA_String             s    = UA_STRING("bar");      // an EngineeringUnits that is no EUInformation
  UA_VariableAttributes attr = UA_VariableAttributes_default;
  UA_Variant_setScalar(&attr.value, &s, T(STRING));
  UA_Server_addVariableNode(server, nodeId("text.unit"), nodeId("text"), UA_NODEID_NUMERIC(0, UA_NS0ID_HASPROPERTY), UA_QUALIFIEDNAME(0, "EngineeringUnits"),
                            UA_NODEID_NUMERIC(0, UA_NS0ID_PROPERTYTYPE), attr, NULL, NULL);

  opcuaTestStart();
  add("ns=2;s=Press", BridgeDirectionIn);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));

  for (unsigned int ix = 0; ix < sizeof(v) / sizeof(v[0]); ix++)
  {
    char  id[64];
    char* endP;
    char  node[512];

    snprintf(id, sizeof(id), "\"id\":\"ns=2;s=%s\"", v[ix].id);
    snprintf(node, sizeof(node), "%s", strstr(said(), id));
    endP = strchr(node, '}');
    *endP = 0;

    if ((v[ix].unit != NULL) ? (strstr(node, v[ix].unit) == NULL) : (strstr(node, "\"unit\"") != NULL))
      COR_CHECK_STR(node, (v[ix].unit != NULL) ? v[ix].unit : "no unit");
  }

  ended();
}



//
// A change between the model read and its Variables monitored: the first notification is not the model's value
//
static int (*realSampleIn)(const char* bridgeName, const char* endpoint, const char* json, int64_t publishTime);

static int changedAtOnce(const char* bridgeName, const char* endpoint, const char* json, int64_t publishTime)
{
  if (strstr(json, "\"model\"") != NULL)
    doubleSet("Speed", 2);

  return realSampleIn(bridgeName, endpoint, json, publishTime);
}

COR_TEST(aModelThatChangesAsItIsRead)
{
  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  doubleAdd("Press", "Speed", 1, false);
  doubleAdd("Press", "Force", 1, false);
  opcuaTestStart();
  realSampleIn        = testBroker.sampleIn;
  testBroker.sampleIn = changedAtOnce;
  add("ns=2;s=Press", BridgeDirectionIn);
  COR_CHECK(testBrokerAwait("{\"values\":[{\"id\":\"ns=2;s=Speed\",\"value\":2," ISO "}]}", 1000));
  settled();
  COR_CHECK(strstr(said(), "{\"values\":[{\"id\":\"ns=2;s=Force\"") == NULL);
  ended();
}



COR_TEST(aModelDeepAndWide)
{
  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  for (int ix = 0; ix < 300; ix++)                    // past the first size of every list
  {
    char id[16];
    snprintf(id, sizeof(id), "v%d", ix);
    doubleAdd("Press", id, ix, true);
  }

  char parent[16] = "Press";
  for (int ix = 1; ix <= 20; ix++)                    // the model is cut at depth 16
  {
    char id[16];
    snprintf(id, sizeof(id), "level%d.", ix);
    objectAdd(parent, id, 0, NULL);
    strcpy(parent, id);
  }

  opcuaTestStart();
  add("ns=2;s=Press", BridgeDirectionBoth);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));
  COR_CHECK_INT(count(said(), "\"node\":\"variable\""), 300);
  COR_CHECK(strstr(said(), "ns=2;s=level16.") != NULL);
  COR_CHECK(strstr(said(), "ns=2;s=level17.") == NULL);
  COR_CHECK_INT(driver.publish("ns=2;s=v299", "7"), BRIDGE_OK);
  COR_CHECK(serverAwaitWrite("v299", "7") || serverAwaitWrite("v299", "7.0"));
  ended();
}



//
// A server that hands out references a page at a time (BrowseNext)
//
static UA_StatusCode nextFails = UA_STATUSCODE_GOOD;

static void nextRefused(UA_Client* cP, const void* reqP, const UA_DataType* reqT, void* respP, const UA_DataType* respT)
{
  __real___UA_Client_Service(cP, reqP, reqT, respP, respT);

  if (reqT == T(BROWSENEXTREQUEST))
    ((UA_BrowseNextResponse*) respP)->responseHeader.serviceResult = nextFails;
}

COR_TEST(referencesAPageAtATime)
{
  serverNew();
  UA_Server_getConfig(server)->maxReferencesPerNode = 2;
  objectAdd(NULL, "Press", 0, NULL);
  for (int ix = 0; ix < 9; ix++)
  {
    char id[16];
    snprintf(id, sizeof(id), "v%d", ix);
    doubleAdd("Press", id, ix, true);
  }

  opcuaTestStart();
  add("ns=2;s=Press", BridgeDirectionIn);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));
  COR_CHECK_INT(count(said(), "\"node\":\"variable\""), 9);
  driver.channelDel("ns=2;s=Press");
  settled();
  testBrokerForget();

  __UA_Client_ServiceMock = nextRefused;              // half a model is not handed over: the entities would lose what they have
  nextFails               = UA_STATUSCODE_BADCONTINUATIONPOINTINVALID;
  add("ns=2;s=Press", BridgeDirectionIn);
  COR_CHECK(testBrokerAwait("channelStatusIn opcua ns=2;s=Press 1 the model under 'ns=2;s=Press' could not be read\n", 1000));
  COR_CHECK(strstr(said(), "sampleIn") == NULL);
  __UA_Client_ServiceMock = NULL;
  ended();
}



//
// Pages with nothing in them - an empty array, not none - first, between and last: Part 4, 5.8.3 lets a server hand them out
//
static UA_ReferenceDescription* pressRefs     = NULL;
static size_t                   pressRefsSize = 0;
static int                      nextCalls     = 0;
static bool                     endless       = false;

static void emptyPages(UA_Client* cP, const void* reqP, const UA_DataType* reqT, void* respP, const UA_DataType* respT)
{
  if (reqT == T(BROWSENEXTREQUEST))
  {
    UA_BrowseNextResponse* nextP = (UA_BrowseNextResponse*) respP;
    int                    page  = __atomic_add_fetch(&nextCalls, 1, __ATOMIC_ACQ_REL);

    UA_BrowseNextResponse_init(nextP);
    nextP->results               = UA_BrowseResult_new();
    nextP->resultsSize           = 1;
    nextP->results[0].references = (UA_ReferenceDescription*) UA_EMPTY_ARRAY_SENTINEL;

    if ((page == 2) && (endless == false))
    {
      nextP->results[0].references     = pressRefs;
      nextP->results[0].referencesSize = pressRefsSize;
    }

    if ((page < 4) || (endless == true))
      nextP->results[0].continuationPoint = UA_BYTESTRING_ALLOC("more");
    return;
  }

  __real___UA_Client_Service(cP, reqP, reqT, respP, respT);

  if (reqT == T(BROWSEREQUEST))
  {
    UA_NodeId        press = nodeId("Press");
    UA_BrowseResult* rP    = ((UA_BrowseResponse*) respP)->results;

    if (UA_NodeId_equal(&((const UA_BrowseRequest*) reqP)->nodesToBrowse[0].nodeId, &press) == true)
    {
      if (endless == true)
        UA_Array_delete(rP->references, rP->referencesSize, T(REFERENCEDESCRIPTION));
      else
      {
        pressRefs     = rP->references;
        pressRefsSize = rP->referencesSize;
      }

      nextCalls             = 0;
      rP->references        = (UA_ReferenceDescription*) UA_EMPTY_ARRAY_SENTINEL;
      rP->referencesSize    = 0;
      rP->continuationPoint = UA_BYTESTRING_ALLOC("more");
    }
  }
}

COR_TEST(pagesWithNothingInThem)
{
  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  doubleAdd("Press", "Speed", 1, false);
  opcuaTestStart();
  __UA_Client_ServiceMock = emptyPages;
  COR_CHECK(strstr(inventoryOf("ns=2;s=Press", 1, 3000), "\"name\":\"Speed\"") != NULL);
  __UA_Client_ServiceMock = NULL;
  ended();
}

//
// A server that always has one more page: the plugin is closed all the same, and it is not asked for ever
//
COR_TEST(pagesWithoutEnd)
{
  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  opcuaTestStart();
  endless                 = true;
  __UA_Client_ServiceMock = emptyPages;
  add("ns=2;s=Press", BridgeDirectionIn);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 1 the model under 'ns=2;s=Press' could not be read\n"));
  ended();
}



static void browseFails(UA_Client* cP, const void* reqP, const UA_DataType* reqT, void* respP, const UA_DataType* respT)
{
  __real___UA_Client_Service(cP, reqP, reqT, respP, respT);

  if (reqT == T(BROWSEREQUEST))
    ((UA_BrowseResponse*) respP)->responseHeader.serviceResult = UA_STATUSCODE_BADTIMEOUT;
}

static void readFails(UA_Client* cP, const void* reqP, const UA_DataType* reqT, void* respP, const UA_DataType* respT)
{
  __real___UA_Client_Service(cP, reqP, reqT, respP, respT);

  if (reqT == T(READREQUEST))
    ((UA_ReadResponse*) respP)->responseHeader.serviceResult = UA_STATUSCODE_BADTIMEOUT;
}

COR_TEST(aModelThatCannotBeBrowsed)
{
  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  doubleAdd("Press", "Speed", 1, true);
  opcuaTestStart();

  __UA_Client_ServiceMock = browseFails;              // not an Object with nothing in it: the entities would lose what they have
  add("ns=2;s=Press", BridgeDirectionIn);
  COR_CHECK(testBrokerAwait("channelStatusIn opcua ns=2;s=Press 1 the model under 'ns=2;s=Press' could not be read\n", 1000));
  COR_CHECK(strstr(said(), "sampleIn") == NULL);
  driver.channelDel("ns=2;s=Press");
  settled();
  testBrokerForget();

  __UA_Client_ServiceMock = readFails;                // the value is not known: null
  add("ns=2;s=Press", BridgeDirectionBoth);
  COR_CHECK(await("\"name\":\"Speed\",\"typeName\":\"BaseDataVariableType\",\"typeDefinition\":\"i=63\",\"value\":null}"));
  __UA_Client_ServiceMock = NULL;
  ended();
}



// -----------------------------------------------------------------------------
//
// Methods
//
static char callArguments[1024];

static UA_StatusCode called(UA_Server* serverP, const UA_NodeId* sessionId, void* sessionHandle, const UA_NodeId* methodId, void* methodContext, const UA_NodeId* objectId,
                            void* objectContext, size_t inputSize, const UA_Variant* input, size_t outputSize, UA_Variant* output)
{
  (void) serverP;
  (void) sessionId;
  (void) sessionHandle;
  (void) methodId;
  (void) methodContext;
  (void) objectId;
  (void) objectContext;

  callArguments[0] = 0;
  for (size_t ix = 0; ix < inputSize; ix++)
  {
    UA_ByteString out = UA_BYTESTRING_NULL;
    int           len = strlen(callArguments);

    UA_encodeJson(&input[ix], T(VARIANT), &out, NULL);
    snprintf(&callArguments[len], sizeof(callArguments) - len, "%.*s\n", (int) out.length, (char*) out.data);
    UA_ByteString_clear(&out);
  }

  for (size_t ix = 0; ix < outputSize; ix++)
  {
    UA_UInt32 n = ix + 1;
    UA_Variant_setScalarCopy(&output[ix], &n, T(UINT32));
  }

  return UA_STATUSCODE_GOOD;
}

static UA_StatusCode stopped(UA_Server* serverP, const UA_NodeId* sessionId, void* sessionHandle, const UA_NodeId* methodId, void* methodContext, const UA_NodeId* objectId,
                             void* objectContext, size_t inputSize, const UA_Variant* input, size_t outputSize, UA_Variant* output)
{
  nothing(serverP, sessionId, sessionHandle, methodId, methodContext, objectId, objectContext, inputSize, input, outputSize, output);
  return UA_STATUSCODE_BADINVALIDSTATE;
}

static void methodsStart(void)
{
  UA_Argument in[3]   = { argument("speed", T(DOUBLE), -1), argument("lines", T(STRING), 1), argument("steps", T(INT64), 0) };
  UA_Argument out[2]  = { argument("previous", T(UINT32), -1), argument("", T(UINT32), -1) };
  UA_Argument date[1] = { argument("at", T(DATETIME), -1) };
  UA_Argument own[1]  = { argument("x", T(DOUBLE), -1) };

  own[0].dataType = UA_NODEID_NUMERIC(2, 4711);       // a DataType of the server's own
  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  methodAdd("Press", "Set",   called,  3, in, 2, out);
  methodAdd("Press", "Start", called,  0, NULL, 0, NULL);
  methodAdd("Press", "Stop",  stopped, 0, NULL, 0, NULL);
  methodAdd("Press", "Date",  called,  1, date, 0, NULL);
  methodAdd("Press", "Own",   called,  1, own, 0, NULL);
  opcuaTestStart();
}

#define FAILED  "{\"type\":\"https://uri.etsi.org/ngsi-ld/errors/InternalError\",\"title\":\"The OPC UA method call failed\",\"status\":502,\"detail\":\"%s\"}"

static void callIs(const char* method, const char* input, const char* output, const char* why)
{
  char url[64];
  char line[1024];

  testBrokerForget();
  snprintf(url, sizeof(url), "opcua://ns=2;s=Press/ns=2;s=%s", method);
  COR_CHECK_INT(driver.serviceExecute(url, "e1", input), BRIDGE_OK);
  COR_CHECK(await("serviceUpdateIn opcua e1 "));

  if (why == NULL)
    snprintf(line, sizeof(line), "serviceUpdateIn opcua e1 completed - %s -\n", output);
  else
    snprintf(line, sizeof(line), "serviceUpdateIn opcua e1 failed - - " FAILED "\n", why);

  COR_CHECK_STR(said(), line);
}

COR_TEST(aMethodCalled)
{
  methodsStart();
  callIs("Set", "{\"id\":\"urn:x\",\"type\":\"Press\",\"speed\":12.5,\"lines\":[\"a\",\"b \\\"c\\\"\"],\"steps\":[9007199254740993]}", "{\"previous\":1,\"output2\":2}", NULL);
  COR_CHECK(strstr(callArguments, "12.5") != NULL);
  COR_CHECK(strstr(callArguments, "[\"a\",\"b \\\"c\\\"\"]") != NULL);
  COR_CHECK(strstr(callArguments, "9007199254740993") != NULL);

  callIs("Set", "{\"speed\":1,\"lines\":[],\"steps\":[]}", "{\"previous\":1,\"output2\":2}", NULL);
  callIs("Start", NULL,   "-", NULL);
  callIs("Start", "{}",   "-", NULL);
  callIs("Start", "null", "-", NULL);

  callIs("Stop", NULL, NULL, "the method answered BadInvalidState");
  callIs("Nope", NULL, NULL, "the method answered BadMethodInvalid");
  callIs("Date", "{\"at\":\"2026-10-17T10:00:00Z\"}", NULL, "the input argument 'at': not a DateTime");
  callIs("Own",  "{\"x\":1}", NULL, "the input argument 'x': a DataType this bridge does not convert to");
  callIs("Set", "{\"speed\":1,\"lines\":[]}", NULL, "the input has no 'steps' - an input argument of the method");
  callIs("Set", NULL, NULL, "the input has no 'speed' - an input argument of the method");
  callIs("Set", "{\"speed\":\"fast\",\"lines\":[],\"steps\":[]}", NULL, "the input argument 'speed': not a Double");
  callIs("Set", "{\"speed\":[1],\"lines\":[],\"steps\":[]}", NULL, "the input argument 'speed': not a Double");
  callIs("Set", "{\"speed\":1,\"lines\":\"a\",\"steps\":[]}", NULL, "the input argument 'lines': not an array of String");
  callIs("Set", "{\"speed\":1,\"lines\":[\"a\",\"b\",3],\"steps\":[]}", NULL, "the input argument 'lines': item 2 is not a String");
  callIs("Start", "{\"force\":1}", NULL, "'force' is no input argument of the method");
  callIs("Start", "{\"force\"", NULL, "the input is not JSON");
  callIs("Start", "[1]", NULL, "the input is not an object - a member per input argument");
  ended();
}



//
// A String argument is as long as it is
//
COR_TEST(aLongArgument)
{
  static char text[5001];
  static char input[5100];

  memset(text, 'x', sizeof(text) - 1);
  methodsStart();
  snprintf(input, sizeof(input), "{\"speed\":1,\"lines\":[\"%s\"],\"steps\":[]}", text);
  callIs("Set", input, "{\"previous\":1,\"output2\":2}", NULL);
  ended();
}



COR_TEST(urlsThatNameNoMethod)
{
  static const char* url[] =
  {
    "http://a/b", "opcua://", "opcua://ns=2;s=Press", "opcua://ns=2;s=Press/", "opcua:///ns=2;s=Set", "opcua://Press=1/ns=2;s=Set", "opcua://ns=2;s=Press/Set",
    "opcua://ns=2;s=Press/ns=2;s=Se%", "opcua://ns=2;s=Press/ns=2;s=Se%7", "opcua://ns=2;s=Press/ns=2;s=S%zzt", "opcua://ns=2;s=Press/ns=2;s=S%+1t",
    "opcua://ns=2;s=Press/ns=2;s=S%00t", "opcua://ns=2;s=Press/ns=2;s=S% 7t", "opcua://plc2/ns=2;s=Press/ns=2;s=Set"
  };
  static char longUrl[700] = "opcua://ns=2;s=Press/ns=2;s=";

  methodsStart();

  for (unsigned int ix = 0; ix < sizeof(url) / sizeof(url[0]); ix++)
  {
    if (driver.serviceExecute(url[ix], "e1", NULL) != BRIDGE_NOT_FOUND)
      COR_CHECK_STR(url[ix], "not found");
  }

  memset(&longUrl[strlen(longUrl)], 'x', 600);
  COR_CHECK_INT(driver.serviceExecute(longUrl, "e1", NULL), BRIDGE_NOT_FOUND);
  COR_CHECK_INT(driver.serviceExecute(NULL, "e1", NULL), BRIDGE_NOT_FOUND);
  COR_CHECK_INT(driver.serviceExecute("opcua://ns=2;s=Press/ns=2;s=Start", NULL, NULL), BRIDGE_NOT_FOUND);
  COR_CHECK_INT(driver.serviceCancel("opcua://ns=2;s=Press/ns=2;s=Start", "e1"), BRIDGE_UNSUPPORTED);

  testBrokerForget();
  COR_CHECK_INT(driver.serviceExecute("opcua://ns=2;s=%50ress/ns=2;s=St%61rt", "e2", NULL), BRIDGE_OK);
  COR_CHECK(await("serviceUpdateIn opcua e2 completed - - -\n"));
  ended();
}



static UA_StatusCode callNotSent(UA_Client* cP, const UA_NodeId o, const UA_NodeId m, size_t n, const UA_Variant* inV, UA_ClientAsyncServiceCallback cb, void* userP, UA_UInt32* idP)
{
  (void) cP;
  (void) o;
  (void) m;
  (void) n;
  (void) inV;
  (void) cb;
  (void) userP;
  (void) idP;
  return UA_STATUSCODE_BADCONNECTIONCLOSED;
}

static int answer = 0;

static UA_StatusCode callAnswered(UA_Client* cP, const UA_NodeId o, const UA_NodeId m, size_t n, const UA_Variant* inV, UA_ClientAsyncServiceCallback cb, void* userP, UA_UInt32* idP)
{
  UA_CallResponse     response;
  UA_CallMethodResult result;
  UA_StatusCode       bad[3] = { UA_STATUSCODE_GOOD, UA_STATUSCODE_BADOUTOFRANGE, UA_STATUSCODE_BADTYPEMISMATCH };

  (void) o;
  (void) m;
  (void) n;
  (void) inV;
  (void) idP;
  UA_CallResponse_init(&response);
  UA_CallMethodResult_init(&result);

  if (answer == 0)
    response.responseHeader.serviceResult = UA_STATUSCODE_BADSERVICEUNSUPPORTED;
  else if (answer == 2)
  {
    response.results                = &result;
    response.resultsSize            = 1;
    result.statusCode               = UA_STATUSCODE_BADINVALIDARGUMENT;
    result.inputArgumentResults     = bad;
    result.inputArgumentResultsSize = 3;
  }

  ((UA_ClientAsyncCallCallback) cb)(cP, userP, 1, &response);
  return UA_STATUSCODE_GOOD;
}

COR_TEST(answersThatAreNone)
{
  methodsStart();
  __UA_Client_call_asyncMock = callNotSent;
  callIs("Start", NULL, NULL, "the Call could not be sent (BadConnectionClosed)");
  __UA_Client_call_asyncMock = callAnswered;
  callIs("Start", NULL, NULL, "the server answered BadServiceUnsupported");
  answer = 1;                                         // good, and no result
  callIs("Start", NULL, NULL, "the server answered BadUnexpectedError");
  answer = 2;
  callIs("Start", NULL, NULL, "the method answered BadInvalidArgument - argument 2 BadOutOfRange, argument 3 BadTypeMismatch");
  __UA_Client_call_asyncMock = NULL;

  __UA_Client_ServiceMock = browseFails;              // its arguments cannot be read: not called as if it had none
  callIs("Start", NULL, NULL, "the method's arguments could not be read");
  __UA_Client_ServiceMock = NULL;
  ended();
}


COR_TEST(theInventory)
{
  UA_Argument date[1] = { argument("at", T(DATETIME), -1) };
  UA_Guid     guid    = UA_GUID_NULL;
  char        text[256];

  serverNew();
  pressAdd();
  objectAdd(NULL, "Odd", 0, NULL);
  methodAdd("Odd", "Date", nothing, 1, date, 0, NULL);
  variableAdd("Odd", "Guid", T(GUID), &guid, -1, false);
  opcuaTestStart();

  COR_CHECK_STR(inventoryOf("ns=2;s=Unit/1", 0, 3000),
                "{\"node\":\"object\",\"id\":\"ns=2;s=Unit/1\",\"name\":\"Unit/1\",\"typeName\":\"BaseObjectType\",\"typeDefinition\":\"i=58\",\"hasChildren\":true,"
                "\"references\":[{\"type\":\"HasEffect\",\"target\":\"ns=2;s=Press\"}]}");
  COR_CHECK_STR(inventoryOf("ns=2;s=Hydraulics", 1, 3000),
                "{\"node\":\"folder\",\"id\":\"ns=2;s=Hydraulics\",\"name\":\"Hydraulics\",\"typeName\":\"FolderType\",\"typeDefinition\":\"i=61\",\"children\":["
                "{\"node\":\"variable\",\"id\":\"ns=2;s=Pressure\",\"name\":\"Pressure\",\"typeName\":\"BaseDataVariableType\",\"typeDefinition\":\"i=63\","
                "\"dataType\":\"Double\",\"writable\":true,\"value\":212.5," ISO ",\"unit\":\"BAR\"}]}");
  COR_CHECK(strstr(inventoryOf("ns=2;s=Unit/1", -1, 3000), "\"hasChildren\":true") != NULL);

  //
  // A method that cannot be called has no endpoint: an argument the bridge does not convert; no object it is in
  //
  COR_CHECK(strstr(inventoryOf("ns=2;s=Odd", 1, 3000), "\"name\":\"Date\",\"input\":[{\"name\":\"at\"}],\"output\":[]}") != NULL);
  COR_CHECK(strstr(inventoryOf("ns=2;s=Odd", 1, 3000), "\"dataType\":\"Guid\",\"writable\":false,\"value\":null") != NULL);
  COR_CHECK(strstr(inventoryOf("ns=2;s=Set", 1, 3000), "\"endpoint\"") == NULL);

  const char* objects = inventoryOf(NULL, 9, 5000);   // 5 levels at most: ns0's Server object is deeper
  COR_CHECK(strstr(objects, "{\"node\":\"folder\",\"id\":\"i=85\",\"name\":\"Objects\"") == objects);

  snprintf(text, sizeof(text), "%d the OPC UA server has no node 'ns=2;s=Nope' (BadNodeIdUnknown)", BRIDGE_NOT_FOUND);
  COR_CHECK_STR(inventoryOf("ns=2;s=Nope", 1, 3000), text);
  snprintf(text, sizeof(text), "%d 'Press' is not an OPC UA NodeId", BRIDGE_NOT_FOUND);
  COR_CHECK_STR(inventoryOf("Press", 1, 3000), text);

  failingAttribute              = UA_ATTRIBUTEID_BROWSENAME;
  __UA_Client_readAttributeMock = readTimesOut;
  snprintf(text, sizeof(text), "%d the OPC UA server did not answer the read of 'ns=2;s=Press' (BadTimeout)", BRIDGE_ERR);
  COR_CHECK_STR(inventoryOf("ns=2;s=Press", 1, 3000), text);
  __UA_Client_readAttributeMock = NULL;

  failingAttribute              = UA_ATTRIBUTEID_VALUE;                     // nor a method without arguments
  __UA_Client_readAttributeMock = readTimesOut;
  snprintf(text, sizeof(text), "%d the OPC UA server did not answer the browse of 'ns=2;s=Press'", BRIDGE_ERR);
  COR_CHECK_STR(inventoryOf("ns=2;s=Press", 5, 3000), text);
  driver.serviceExecute("opcua://ns=2;s=Unit%2F1/ns=2;s=Set", "e1", "{\"speed\":1,\"lines\":[]}");
  COR_CHECK(await("the method's arguments could not be read"));
  __UA_Client_readAttributeMock = NULL;

  __UA_Client_ServiceMock = browseFails;              // not a node with nothing in it
  snprintf(text, sizeof(text), "%d the OPC UA server did not answer the browse of 'ns=2;s=Press'", BRIDGE_ERR);
  COR_CHECK_STR(inventoryOf("ns=2;s=Press", 1, 3000), text);
  __UA_Client_ServiceMock = NULL;
  ended();
}



//
// The asker has gone: the client's thread frees the request - answered late, or at close not at all
//
//
// The server's own ReferenceTypes are references by their name; a node of another server is not walked into; an argument of a
// DataType the server made up has no valueType
//
static void remoteTank(UA_Client* cP, const void* reqP, const UA_DataType* reqT, void* respP, const UA_DataType* respT)
{
  UA_NodeId tank = nodeId("Remote");

  __real___UA_Client_Service(cP, reqP, reqT, respP, respT);

  if (reqT != T(BROWSEREQUEST))
    return;

  UA_BrowseResult* rP = ((UA_BrowseResponse*) respP)->results;

  for (size_t ix = 0; ix < rP->referencesSize; ix++)
  {
    if (UA_NodeId_equal(&rP->references[ix].nodeId.nodeId, &tank) == true)
      rP->references[ix].nodeId.serverIndex = 1;
  }
}

COR_TEST(whatIsNotOfNamespace0)
{
  UA_ReferenceTypeAttributes attr   = UA_ReferenceTypeAttributes_default;
  UA_Argument                own[1] = { argument("recipe", T(DOUBLE), -1) };

  own[0].dataType = UA_NODEID_NUMERIC(2, 4711);

  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  objectAdd(NULL, "Tank", 0, NULL);
  objectAdd("Press", "Remote", 0, NULL);
  methodAdd("Press", "Load", nothing, 1, own, 0, NULL);
  COR_CHECK_INT(UA_Server_addReferenceTypeNode(server, UA_NODEID_STRING(2, "Feeds"), UA_NODEID_NUMERIC(0, UA_NS0ID_NONHIERARCHICALREFERENCES),
                                               UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE), UA_QUALIFIEDNAME(2, "Feeds"), attr, NULL, NULL), UA_STATUSCODE_GOOD);
  COR_CHECK_INT(UA_Server_addReference(server, nodeId("Press"), UA_NODEID_STRING(2, "Feeds"), UA_EXPANDEDNODEID_STRING(2, "Tank"), true), UA_STATUSCODE_GOOD);
  opcuaTestStart();
  __UA_Client_ServiceMock = remoteTank;

  const char* press = inventoryOf("ns=2;s=Press", 2, 3000);

  COR_CHECK(strstr(press, "\"references\":[{\"type\":\"Feeds\",\"target\":\"ns=2;s=Tank\"}]") != NULL);
  COR_CHECK(strstr(press, "\"input\":[{\"name\":\"recipe\"}]") != NULL);
  COR_CHECK(strstr(press, "Remote") == NULL);
  __UA_Client_ServiceMock = NULL;
  ended();
}



COR_TEST(anInventoryNotWaitedFor)
{
  char text[256];

  serverNew();
  pressAdd();
  opcuaTestStart();
  serverFreeze(true);
  snprintf(text, sizeof(text), "%d the OPC UA server did not answer within 20 ms", BRIDGE_ERR);
  COR_CHECK_STR(inventoryOf("ns=2;s=Press", 1, 20), text);
  serverFreeze(false);
  COR_CHECK(strstr(inventoryOf("ns=2;s=Press", 1, 3000), "\"node\":\"object\"") != NULL);

  serverFreeze(true);
  COR_CHECK_STR(inventoryOf("ns=2;s=Press", 1, 20), text);                  // the client's thread is in this one
  COR_CHECK_STR(inventoryOf("ns=2;s=Press", 1, 20), text);                  // and this one is queued
  snprintf(text, sizeof(text), "%d the OPC UA server did not answer within 999 ms", BRIDGE_ERR);
  COR_CHECK_STR(inventoryOf("ns=2;s=Press", 1, 999), text);
  driver.close();
  serverEnd();
}



// -----------------------------------------------------------------------------
//
// The connection
//
// What the server has sent when the plugin disconnects is still taken in, inside the disconnect: its item is there
//
static UA_StatusCode disconnectLater(UA_Client* cP)
{
  struct timespec ts = { 0, 50 * 1000 * 1000 };

  doubleSet("Level", 2);
  nanosleep(&ts, NULL);                               // the notification is in the client's socket
  return __real_UA_Client_disconnect(cP);
}

COR_TEST(aChangeAsThePluginDisconnects)
{
  serverNew();
  doubleAdd(NULL, "Level", 1, false);
  opcuaTestStart();
  add("ns=2;s=Level", BridgeDirectionIn);
  COR_CHECK(await("sampleIn opcua ns=2;s=Level 1 " AT "\n"));
  UA_Client_disconnectMock = disconnectLater;
  driver.close();
  UA_Client_disconnectMock = NULL;
  serverEnd();
}



//
// Why there is no connection is said once per endpoint, not on every try - and to one that is added in the meantime
//
COR_TEST(anEndpointAddedWithNoServer)
{
  serverPort = 9;
  COR_CHECK_INT(driverStart("{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:%d\" } }"), BRIDGE_OK);
  COR_CHECK_INT(add("ns=2;s=Level", BridgeDirectionIn), BRIDGE_OK);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Level 1 the OPC UA server opc.tcp://127.0.0.1:9 cannot be reached ("));
  COR_CHECK_INT(add("ns=2;s=Pressure", BridgeDirectionIn), BRIDGE_OK);
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Pressure 1 the OPC UA server opc.tcp://127.0.0.1:9 cannot be reached ("));
  COR_CHECK_INT(count(said(), "channelStatusIn opcua ns=2;s=Level "), 1);
  driver.close();
  filesEnd();
}



COR_TEST(aServerThatIsNotThere)
{
  char reason[256];
  char text[512];

  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  methodAdd("Press", "Start", called, 0, NULL, 0, NULL);
  doubleAdd(NULL, "Setpoint", 1, true);

  COR_CHECK_INT(driverStart("{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:%d\" } }"), BRIDGE_OK);      // it does not hold the start up
  COR_CHECK_INT(add("ns=2;s=Setpoint", BridgeDirectionBoth), BRIDGE_OK);
  snprintf(reason, sizeof(reason), "the OPC UA server opc.tcp://127.0.0.1:%d cannot be reached (", serverPort);
  COR_CHECK(strstr(inventoryOf(NULL, 1, 100), "connected") || strstr(inventoryOf(NULL, 1, 100), reason));
  COR_CHECK_INT(driver.publish("ns=2;s=Setpoint", "2"), BRIDGE_ERR);

  driver.serviceExecute("opcua://ns=2;s=Press/ns=2;s=Start", "e1", NULL);
  COR_CHECK(await("serviceUpdateIn opcua e1 failed"));
  COR_CHECK(strstr(said(), "\"detail\":\"the OPC UA server cannot be reached\"") != NULL);

  serverUp();
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Setpoint 0 -\n"));
  COR_CHECK(await("sampleIn opcua ns=2;s=Setpoint 1 " AT "\n"));

  //
  // Lost: each endpoint dormant, a write refused; back, each set up again
  //
  testBrokerForget();
  serverDown();
  snprintf(text, sizeof(text), "channelStatusIn opcua ns=2;s=Setpoint 1 %s", reason);
  COR_CHECK(await(text));
  COR_CHECK_INT(driver.publish("ns=2;s=Setpoint", "2"), BRIDGE_ERR);
  COR_CHECK(strstr(inventoryOf(NULL, 1, 100), reason) != NULL);

  testBrokerForget();
  doubleSet("Setpoint", 5);
  serverUp();
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Setpoint 0 -\n"));
  COR_CHECK(await("sampleIn opcua ns=2;s=Setpoint 5 " AT "\n"));
  COR_CHECK_STR(serverWrites(), "");
  ended();
}



//
// Asked for with the server gone, and not known yet: answered, not left to time out
//
COR_TEST(askedForAsTheServerGoes)
{
  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  methodAdd("Press", "Start", called, 0, NULL, 0, NULL);
  opcuaTestStart();
  serverFreeze(true);
  driver.serviceExecute("opcua://ns=2;s=Press/ns=2;s=Start", "e1", NULL);
  driver.serviceExecute("opcua://ns=2;s=Press/ns=2;s=Start", "e2", NULL);
  serverDown();
  COR_CHECK(await("serviceUpdateIn opcua e1 failed"));
  COR_CHECK(await("serviceUpdateIn opcua e2 failed"));
  driver.close();
  serverEnd();
}



static UA_CreateSubscriptionResponse noSubscription(UA_Client* cP, const UA_CreateSubscriptionRequest r, void* ctx, SubStatus s, SubGone d)
{
  UA_CreateSubscriptionResponse response;

  (void) cP;
  (void) r;
  (void) ctx;
  (void) s;
  (void) d;
  UA_CreateSubscriptionResponse_init(&response);
  response.responseHeader.serviceResult = UA_STATUSCODE_BADTOOMANYSUBSCRIPTIONS;
  return response;
}

COR_TEST(aServerWithNoSubscriptionToGive)
{
  char text[256];

  serverNew();
  doubleAdd(NULL, "Level", 1, false);
  serverUp();
  UA_Client_Subscriptions_createMock = noSubscription;
  COR_CHECK_INT(driverStart("{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:%d\" } }"), BRIDGE_OK);
  add("ns=2;s=Level", BridgeDirectionIn);
  snprintf(text, sizeof(text), "channelStatusIn opcua ns=2;s=Level 1 the OPC UA server opc.tcp://127.0.0.1:%d gives no subscription (BadTooManySubscriptions)\n", serverPort);
  COR_CHECK(testBrokerAwait(text, 3000));
  UA_Client_Subscriptions_createMock = NULL;
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Level 0 -\n"));
  COR_CHECK_INT(count(said(), "gives no subscription"), 1);                 // said once, not each time
  ended();
}



//
// A Bridge going away with work not done: a Call queued or sent is answered
//
COR_TEST(aBridgeClosedWithCallsWaiting)
{
  void* bridge = NULL;
  char  err[256];
  char  options[256];

  serverNew();
  objectAdd(NULL, "Press", 0, NULL);
  methodAdd("Press", "Start", called, 0, NULL, 0, NULL);
  doubleAdd(NULL, "Level", 1, true);
  opcuaTestStart();

  snprintf(options, sizeof(options), "{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:%d\", \"publishingIntervalMs\": 5, \"samplingIntervalMs\": 5 } }", serverPort);
  COR_CHECK_INT(driver.bridgeAdd("plc2", options, &bridge, err, sizeof(err)), BRIDGE_OK);
  driver.instChannelAdd(bridge, "ns=2;s=Level", BridgeChannelTypeChannel, BridgeChannelTopic, BridgeDirectionBoth, NULL);
  COR_CHECK(await("channelStatusIn plc2 ns=2;s=Level 0 -\n"));

  serverFreeze(true);
  driver.serviceExecute("opcua://plc2/ns=2;s=Press/ns=2;s=Start", "e1", NULL);
  driver.serviceExecute("opcua://plc2/ns=2;s=Press/ns=2;s=Start", "e2", NULL);
  driver.serviceExecute("opcua://plc2/ns=2;s=Press/ns=2;s=Start", "e3", NULL);
  driver.instPublish(bridge, "ns=2;s=Level", "2");
  driver.bridgeDel(bridge);
  COR_CHECK_INT(count(said(), "serviceUpdateIn plc2 e"), 3);
  serverFreeze(false);
  ended();
}



// -----------------------------------------------------------------------------
//
// Memory - whichever allocation it is that fails: refused, dormant or lost, and no more
//
COR_TEST(noMemoryForACall)
{
  int n;

  serverNew();
  pressAdd();
  doubleAdd(NULL, "Level", 1, true);
  opcuaTestStart();

  static const struct { const char* what; int least; } v[] = { { "add", 2 }, { "write", 2 }, { "execute", 4 }, { "inventory", 3 }, { "del", 1 } };

  for (int ix = 0; ix < 5; ix++)
  {
    for (n = 0; n < 20; n++)
    {
      char*       json = NULL;
      char        err[128];
      int         r    = BRIDGE_OK;

      if (ix == 1)
        COR_CHECK(await("channelStatusIn opcua ns=2;s=Level 0 -\n"));

      memoryFails(n, false);
      if (ix == 0) r = add("ns=2;s=Level", BridgeDirectionBoth);
      if (ix == 1) r = driver.publish("ns=2;s=Level", "\"x\"") == BRIDGE_BAD_INPUT ? driver.publish("ns=2;s=Level", "2") : BRIDGE_ERR;
      if (ix == 2) r = driver.serviceExecute("opcua://ns=2;s=Press/ns=2;s=Set", "e1", "{}");
      if (ix == 3) r = driver.inventory("ns=2;s=Press", 1, 3000, &json, err, sizeof(err));
      if (ix == 4) r = driver.channelDel("ns=2;s=Level");
      bool hit = memoryFailed();
      memoryBack();
      free(json);

      if (hit == false)
      {
        COR_CHECK_INT(r, BRIDGE_OK);
        break;
      }

      if (r != BRIDGE_ERR)
        COR_CHECK_STR(v[ix].what, "refused");
    }

    if (n < v[ix].least)
      COR_CHECK_STR(v[ix].what, "more allocations");
  }

  settled();
  ended();
}



//
// Every allocation of the client's thread failing in turn: a third of them per test
//
static void noMemory(int first)
{
  serverNew();
  pressAdd();
  doubleAdd(NULL, "Level", 1, true);
  opcuaTestStart();

  int n;

  for (n = first; n < 2000; n += 3)
  {
    memoryFails(n, true);
    add("ns=2;s=Level", BridgeDirectionBoth);
    add("ns=2;s=Press", BridgeDirectionBoth);
    driver.serviceExecute("opcua://ns=2;s=Unit%2F1/ns=2;s=Set", "e1", "{\"speed\":1,\"lines\":[\"a\"]}");
    COR_CHECK(await("serviceUpdateIn opcua e1 "));
    COR_CHECK(await("opcua ns=2;s=Press "));
    COR_CHECK(await("opcua ns=2;s=Level "));
    driver.publish("ns=2;s=Level", "2");
    driver.publish("ns=2;s=Pressure", "2");
    inventoryOf("ns=2;s=Press", 2, 3000);

    bool hit = memoryFailed();
    memoryBack();
    driver.channelDel("ns=2;s=Level");
    driver.channelDel("ns=2;s=Press");
    inventoryOf("ns=2;s=Press", 0, 3000);             // both gone
    testBrokerForget();

    if (hit == false)
      break;
  }

  COR_CHECK((n > 50) && (n < 2000));

  add("ns=2;s=Press", BridgeDirectionBoth);           // and all is well
  COR_CHECK(await("channelStatusIn opcua ns=2;s=Press 0 -\n"));
  COR_CHECK(await(pressModel + sizeof(pressModel) - 60));
  ended();
}

COR_TEST(noMemoryForTheClient)   { noMemory(0); }
COR_TEST(noMemoryForTheClient2)  { noMemory(1); }
COR_TEST(noMemoryForTheClient3)  { noMemory(2); }
