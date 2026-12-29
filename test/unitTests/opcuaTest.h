#ifndef TEST_OPCUATEST_H_
#define TEST_OPCUATEST_H_

//
// FILE            opcuaTest.h
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// The plugin between its two peers: corBridge's bridgeTestBroker, and an OPC UA server of the test's own - open62541's, in this
// process, on a free port of the loopback interface
//
#include <stdbool.h>                                  // bool

#include <open62541/server.h>                         // UA_Server

#include "corBase/corUnitTest.h"                      // COR_TEST, COR_CHECK*
#include "corBridge/BridgeDriver.h"                   // BridgeDriver
#include "corBridge/bridgeTestBroker.h"               // testBroker*



// -----------------------------------------------------------------------------
//
// driverStart - the plugin registered in 'driver' and its init given a file with "opcua": member (a %d in it: the server's port)
//
extern BridgeDriver driver;
extern int          driverStart(const char* member);

//
// opcuaTestStart - ... with "server" { "url": the server's, 5 ms intervals }, connected to it when it returns
//
extern void         opcuaTestStart(void);



// -----------------------------------------------------------------------------
//
// fileMake - a file in the test's own directory, removed by filesEnd; its path
//
extern const char* fileMake(const char* name, const char* content);
extern void        filesEnd(void);



// -----------------------------------------------------------------------------
//
// The server. Its nodes are in namespace 2, their NodeIds "ns=2;s=<id>"; a parent NULL is the Objects folder
//
// serverNew ... nodes added ... serverUp; serverDown, and serverUp again: the same server, the same nodes.
//
// objectAdd     refType 0: Organizes; type NULL: BaseObjectType, "folder": FolderType, else an ObjectType made with typeAdd
// variableAdd   n values of the type (-1: a scalar), with the SourceTimestamp 2026-10-17T10:00:00Z
// variableSet   the server's own change of the value - at the same SourceTimestamp, or 'at' (UA_DateTime)
// serverValue   the value now, as UA_encodeJson has it (another author's JSON than the plugin's)
// serverWrites  the Writes clients have made: "<id> <value>\n"...; serverAwaitWrite: until one is that, 3 s
//
extern UA_Server*  server;
extern int         serverPort;

extern void        serverNew(void);
extern void        serverUp(void);
extern void        serverDown(void);
extern void        serverEnd(void);
extern void        serverFreeze(bool freeze);         // it answers nothing

extern UA_NodeId   nodeId(const char* id);
extern void        typeAdd(const char* id);
extern void        objectAdd(const char* parent, const char* id, UA_UInt32 refType, const char* type);
extern void        variableAdd(const char* parent, const char* id, const UA_DataType* typeP, const void* valueP, int n, bool writable);
extern void        variableSetAt(const char* id, const UA_DataType* typeP, const void* valueP, UA_DateTime at);
extern void        variableSet(const char* id, const UA_DataType* typeP, const void* valueP);
extern void        doubleSet(const char* id, double value);
extern void        doubleAdd(const char* parent, const char* id, double value, bool writable);
extern const char* serverValue(const char* id);
extern const char* serverWrites(void);
extern bool        serverAwaitWrite(const char* id, const char* value);



// -----------------------------------------------------------------------------
//
// settled - what the server had to notify and what the plugin had to do is done, and nothing else comes: 'Fence', a Variable
// of the server that opcuaTestStart carries, is changed and awaited, three times. said: what the plugin has said to the broker, but for the Fence's
//
extern void        settled(void);
extern const char* said(void);



// -----------------------------------------------------------------------------
//
// memoryFails - the allocation n (0: the next) of the plugin's and cor libraries' code fails: on this thread only, or on the
// client's only; memoryFailed: whether there was one; memoryBack: no more
//
extern void memoryFails(int n, bool clientThread);
extern bool memoryFailed(void);
extern void memoryBack(void);

#endif  // TEST_OPCUATEST_H_
