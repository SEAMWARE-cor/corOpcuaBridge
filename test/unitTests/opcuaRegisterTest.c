//
// FILE            opcuaRegisterTest.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// The seam: the plugin registered, given Channels, and Bridges made over the broker's API
//
#include <errno.h>                                    // EAGAIN
#include <stdio.h>                                    // snprintf, FILE
#include <stdlib.h>                                   // free
#include <string.h>                                   // strstr

#include "mocks.h"                                    // *Mock
#include "opcuaTest.h"                                // driver, driverStart, server*

extern void bridgeRegister(BridgeDriver* driverP);

#define SERVER  "{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:%d\", \"publishingIntervalMs\": 5, \"samplingIntervalMs\": 5 } }"



COR_TEST(registerFillsWhatTheBrokerHas)
{
  BridgeDriver d = { 0 };                             // a broker from before the handshake

  bridgeRegister(&d);
  COR_CHECK_STR(d.alias, "opcua");
  COR_CHECK_INT(d.abiVersion, BRIDGE_ABI_VERSION);
  COR_CHECK((d.channelAdd != NULL) && (d.channelAddInfo == NULL) && (d.serviceExecute == NULL) && (d.inventory == NULL) && (d.bridgeAdd == NULL));
  COR_CHECK(strncmp(d.versionInfo(), "opcua 0.1.0 (open62541 1.", 25) == 0);

  d = (BridgeDriver) { .abiVersion = 11 };
  bridgeRegister(&d);
  COR_CHECK_STR(d.serviceSchemes, "opcua");
  COR_CHECK((d.channelAddInfo != NULL) && (d.serviceExecute != NULL) && (d.serviceCancel != NULL) && (d.inventory == NULL) && (d.bridgeAdd == NULL));

  d = (BridgeDriver) { .abiVersion = 17 };
  bridgeRegister(&d);
  COR_CHECK((d.inventory != NULL) && (d.bridgeAdd != NULL) && (d.bridgeUpdate != NULL) && (d.bridgeDel != NULL) && (d.instChannelAdd != NULL) &&
            (d.instChannelDel != NULL) && (d.instPublish != NULL) && (d.instInventory != NULL));
}



COR_TEST(aFileWithNoServer)
{
  char* json = NULL;
  char  err[128];

  COR_CHECK_INT(driverStart("{ \"ngsild\": {} }"), BRIDGE_OK);              // its Bridges are made over the API
  COR_CHECK_INT(driver.channelAdd("ns=2;s=Level", BridgeChannelTopic, BridgeDirectionIn), BRIDGE_BAD_INPUT);
  COR_CHECK_STR(testBrokerSaid(), "channelStatusIn opcua ns=2;s=Level 1 this Bridge has no server - set opcua.server.url in the bridge configuration\n");
  COR_CHECK_INT(driver.channelDel("ns=2;s=Level"), BRIDGE_NOT_FOUND);
  COR_CHECK_INT(driver.publish("ns=2;s=Level", "1"), BRIDGE_NOT_FOUND);
  COR_CHECK_INT(driver.inventory(NULL, 1, 100, &json, err, sizeof(err)), BRIDGE_ERR);
  COR_CHECK_STR(err, "this Bridge has no server");
  COR_CHECK_INT(driver.serviceExecute("opcua://ns=2;s=A/ns=2;s=B", "e1", NULL), BRIDGE_NOT_FOUND);
  COR_CHECK_INT(driver.serviceExecute("opcua://plc2/ns=2;s=A/ns=2;s=B", "e1", NULL), BRIDGE_NOT_FOUND);
  driver.close();

  COR_CHECK_INT(driver.init(NULL, &testBroker), BRIDGE_OK);
  COR_CHECK_INT(driver.init("/nowhere/bridges.json", &testBroker), BRIDGE_OK);
  driver.close();
  filesEnd();
}



static size_t halfRead(void* buf, size_t size, size_t n, FILE* fP)
{
  (void) buf;
  (void) size;
  (void) fP;
  return n / 2;
}

static UA_StatusCode noDefaults(UA_ClientConfig* configP)
{
  (void) configP;
  return UA_STATUSCODE_BADOUTOFMEMORY;
}

static UA_Client* noClient(const UA_ClientConfig* configP)
{
  UA_ClientConfig_clear((UA_ClientConfig*) configP);
  return NULL;
}

static int noThread(pthread_t* tidP, const pthread_attr_t* attrP, ThreadFunc func, void* arg)
{
  (void) tidP;
  (void) attrP;
  (void) func;
  (void) arg;
  return EAGAIN;
}

COR_TEST(aServerThatCannotBeUsed)
{
  static const char* bad[] = { "{}", "1", "{ \"url\": 1 }", "{ \"url\": \"http://localhost\" }", "{ \"url\": \"opc.tcp://localhost\", \"security\": 1 }" };

  for (unsigned int ix = 0; ix < sizeof(bad) / sizeof(bad[0]); ix++)
  {
    char member[256];

    snprintf(member, sizeof(member), "{ \"server\": %s }", bad[ix]);
    COR_CHECK_INT(driverStart(member), BRIDGE_ERR);
    driver.close();
  }

  serverPort = 9;
  UA_ClientConfig_setDefaultMock = noDefaults;
  COR_CHECK_INT(driverStart(SERVER), BRIDGE_ERR);
  UA_ClientConfig_setDefaultMock = NULL;

  UA_Client_newWithConfigMock = noClient;
  COR_CHECK_INT(driverStart(SERVER), BRIDGE_ERR);
  UA_Client_newWithConfigMock = NULL;

  pthread_createMock = noThread;
  COR_CHECK_INT(driverStart(SERVER), BRIDGE_ERR);
  pthread_createMock = NULL;

  freadMock = halfRead;                               // the file's text was not read: no server in it
  COR_CHECK_INT(driverStart(SERVER), BRIDGE_OK);
  freadMock = NULL;
  driver.close();

  //
  // An interval that is none: the default
  //
  COR_CHECK_INT(driverStart("{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:%d\", \"publishingIntervalMs\": -1, \"samplingIntervalMs\": 12.5 } }"), BRIDGE_OK);
  driver.close();
  filesEnd();
}



COR_TEST(whatAChannelMayBe)
{
  opcuaTestStart();
  COR_CHECK_INT(driver.channelAddInfo("ns=2;s=A", BridgeChannelTopic, BridgeDirectionIn, " [ ]"), BRIDGE_OK);
  COR_CHECK_INT(driver.channelAddInfo("ns=2;s=B", BridgeChannelTopic, BridgeDirectionIn, "[{\"key\":\"rate\",\"value\":\"1\"}]"), BRIDGE_BAD_INPUT);
  COR_CHECK(strstr(said(), "channelStatusIn opcua ns=2;s=B 1 this bridge takes no channelInfo keys\n") != NULL);
  testBrokerForget();
  COR_CHECK_INT(driver.channelAdd("ns=2;s=B", BridgeChannelService, BridgeDirectionIn), BRIDGE_UNSUPPORTED);
  COR_CHECK(strstr(said(), "channelStatusIn opcua ns=2;s=B 1 this bridge carries topics only") != NULL);

  testBroker.abiVersion = 10;                         // a broker with neither channelStatusIn nor serviceUpdateIn
  settled();
  testBrokerForget();
  COR_CHECK_INT(driver.channelAdd("B", BridgeChannelTopic, BridgeDirectionIn), BRIDGE_BAD_INPUT);
  COR_CHECK_INT(driver.channelAdd("ns=2;s=C", BridgeChannelTopic, BridgeDirectionIn), BRIDGE_OK);
  COR_CHECK_INT(driver.serviceExecute("opcua://ns=2;s=A/ns=2;s=B", "e1", NULL), BRIDGE_OK);
  settled();
  COR_CHECK_STR(said(), "");
  driver.close();
  serverEnd();
}



//
// A broker that does not take what it is given: logged, and the next is given
//
COR_TEST(aBrokerThatRefuses)
{
  serverNew();
  doubleAdd(NULL, "Level", 1, false);
  opcuaTestStart();
  testBrokerAnswer = BRIDGE_BAD_INPUT;
  driver.channelAdd("ns=2;s=Level", BridgeChannelTopic, BridgeDirectionIn);
  driver.serviceExecute("opcua://ns=2;s=A/ns=2;s=B", "e1", NULL);
  COR_CHECK(testBrokerAwait("serviceUpdateIn opcua e1 failed", 3000));
  doubleSet("Level", 2);
  COR_CHECK(testBrokerAwait("sampleIn opcua ns=2;s=Level 2 ", 3000));
  driver.close();
  serverEnd();
}



COR_TEST(bridgesThatCannotBeMade)
{
  void* one = NULL;
  char  err[512];

  COR_CHECK_INT(driverStart("{ \"ngsild\": {} }"), BRIDGE_OK);

  static const char* bad[] = { "", "1", "{}", "{ \"server\": 1 }", "{ \"server\": { \"url\": \"\" } }" };

  for (unsigned int ix = 0; ix < sizeof(bad) / sizeof(bad[0]); ix++)
  {
    err[0] = 0;
    COR_CHECK_INT(driver.bridgeAdd("one", bad[ix], &one, err, sizeof(err)), BRIDGE_BAD_INPUT);
    COR_CHECK(strstr(err, "server") != NULL);
  }

  for (int n = 0; n < 5; n++)                         // the Bridge, its name, its options; the connection and its texts
  {
    memoryFails(n, false);
    COR_CHECK(driver.bridgeAdd("one", "{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:9\" } }", &one, err, sizeof(err)) != BRIDGE_OK);
    memoryBack();
    COR_CHECK_STR(err, "out of memory");
  }

  driver.close();
  filesEnd();
}



COR_TEST(bridgesMadeOverTheApi)
{
  void* one = NULL;
  void* two = NULL;
  char* json = NULL;
  char  err[512];
  char  options[256];
  char  slow[256];

  serverNew();
  doubleAdd(NULL, "Level", 1, true);
  opcuaTestStart();
  snprintf(options, sizeof(options), SERVER, serverPort);
  snprintf(slow, sizeof(slow), "{ \"server\": { \"url\": \"opc.tcp://127.0.0.1:%d\" } }", serverPort);

  COR_CHECK_INT(driver.bridgeAdd("one", options, &one, err, sizeof(err)), BRIDGE_OK);
  COR_CHECK_INT(driver.bridgeAdd("two", options, &two, err, sizeof(err)), BRIDGE_OK);
  COR_CHECK_INT(driver.instChannelAdd(one, "ns=2;s=Level", BridgeChannelTypeChannel, BridgeChannelTopic, BridgeDirectionBoth, NULL), BRIDGE_OK);
  COR_CHECK(testBrokerAwait("sampleIn one ns=2;s=Level 1 ", 5000));
  COR_CHECK(testBrokerAwait("channelStatusIn one ns=2;s=Level 0 -\n", 5000));
  COR_CHECK_INT(driver.instPublish(one, "ns=2;s=Level", "2"), BRIDGE_OK);
  COR_CHECK_INT(driver.instPublish(two, "ns=2;s=Level", "2"), BRIDGE_NOT_FOUND);
  COR_CHECK(serverAwaitWrite("Level", "2") || serverAwaitWrite("Level", "2.0"));
  COR_CHECK_INT(driver.instInventory(one, "ns=2;s=Level", 0, 3000, &json, err, sizeof(err)), BRIDGE_OK);
  COR_CHECK(strstr(json, "\"dataType\":\"Double\"") != NULL);
  free(json);
  COR_CHECK_INT(driver.instChannelDel(one, "ns=2;s=Level"), BRIDGE_OK);
  COR_CHECK_INT(driver.instChannelDel(one, "ns=2;s=Level"), BRIDGE_NOT_FOUND);

  COR_CHECK_INT(driver.serviceExecute("opcua://one/ns=2;s=A/ns=2;s=B", "e1", NULL), BRIDGE_OK);
  COR_CHECK(testBrokerAwait("serviceUpdateIn one e1 failed", 3000));
  COR_CHECK_INT(driver.serviceExecute("opcua://three/ns=2;s=A/ns=2;s=B", "e1", NULL), BRIDGE_NOT_FOUND);

  //
  // Options that cannot be used leave the Bridge as it was
  //
  COR_CHECK_INT(driver.instChannelAdd(one, "ns=2;s=Level", BridgeChannelTypeChannel, BridgeChannelTopic, BridgeDirectionBoth, NULL), BRIDGE_OK);
  testBrokerForget();
  COR_CHECK_INT(driver.bridgeUpdate(one, "{}", err, sizeof(err)), BRIDGE_BAD_INPUT);
  doubleSet("Level", 3);
  COR_CHECK(testBrokerAwait("sampleIn one ns=2;s=Level 3 ", 3000));
  COR_CHECK_INT(driver.bridgeUpdate(one, slow, err, sizeof(err)), BRIDGE_OK);
  COR_CHECK_INT(driver.instPublish(one, "ns=2;s=Level", "4"), BRIDGE_NOT_FOUND);         // the broker hands them over again

  driver.bridgeDel(one);
  COR_CHECK_INT(driver.serviceExecute("opcua://one/ns=2;s=A/ns=2;s=B", "e1", NULL), BRIDGE_NOT_FOUND);
  driver.close();                                     // and 'two' with it
  serverEnd();
}
