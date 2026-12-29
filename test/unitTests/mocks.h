#ifndef TEST_MOCKS_H_
#define TEST_MOCKS_H_

//
// FILE            mocks.h
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// The functions of the system, and of open62541, that a unit test can replace (corBase corUnitTest.h, COR_MOCK) - one line
// each, the makefile reads them. open62541's typed functions are inline: they end in the __UA_Client_* ones. Its own calls to
// malloc are not seen (a shared library's)
//
#include <pthread.h>                                  // pthread_t
#include <stdio.h>                                    // FILE
#include <stdlib.h>                                   // size_t

#include <open62541/client.h>                         // UA_Client, UA_ClientConfig
#include <open62541/client_highlevel.h>               // UA_AttributeId
#include <open62541/client_highlevel_async.h>         // UA_ClientAsyncServiceCallback
#include <open62541/client_subscriptions.h>           // UA_MonitoredItemCreateResult

#include "corBase/corUnitTest.h"                      // COR_MOCK

typedef void* (*ThreadFunc)(void*);
typedef UA_MonitoredItemCreateRequest               ItemRequest;
typedef UA_Client_DataChangeNotificationCallback    ItemCallback;
typedef UA_Client_DeleteMonitoredItemCallback       ItemGone;
typedef UA_Client_StatusChangeNotificationCallback  SubStatus;
typedef UA_Client_DeleteSubscriptionCallback        SubGone;

COR_MOCK(void*, malloc, (size_t size), (size))
COR_MOCK(void*, calloc, (size_t n, size_t size), (n, size))
COR_MOCK(void*, realloc, (void* p, size_t size), (p, size))
COR_MOCK(char*, strdup, (const char* s), (s))
COR_MOCK(size_t, fread, (void* buf, size_t size, size_t n, FILE* fP), (buf, size, n, fP))
COR_MOCK(int, pthread_create, (pthread_t* tidP, const pthread_attr_t* attrP, ThreadFunc func, void* arg), (tidP, attrP, func, arg))
COR_MOCK(UA_StatusCode, UA_ClientConfig_setDefault, (UA_ClientConfig* configP), (configP))
COR_MOCK(UA_Client*, UA_Client_newWithConfig, (const UA_ClientConfig* configP), (configP))
COR_MOCK(UA_StatusCode, UA_Client_disconnect, (UA_Client* cP), (cP))
COR_MOCK(void, __UA_Client_Service, (UA_Client* cP, const void* reqP, const UA_DataType* reqT, void* respP, const UA_DataType* respT), (cP, reqP, reqT, respP, respT))
COR_MOCK(UA_StatusCode, __UA_Client_readAttribute, (UA_Client* cP, const UA_NodeId* idP, UA_AttributeId a, void* outP, const UA_DataType* t), (cP, idP, a, outP, t))
COR_MOCK(UA_StatusCode, __UA_Client_writeAttribute, (UA_Client* cP, const UA_NodeId* idP, UA_AttributeId a, const void* inP, const UA_DataType* t), (cP, idP, a, inP, t))
COR_MOCK(UA_CreateSubscriptionResponse, UA_Client_Subscriptions_create, (UA_Client* cP, const UA_CreateSubscriptionRequest r, void* ctx, SubStatus s, SubGone d), (cP, r, ctx, s, d))
COR_MOCK(UA_MonitoredItemCreateResult, UA_Client_MonitoredItems_createDataChange, (UA_Client* cP, UA_UInt32 sub, UA_TimestampsToReturn ts, const ItemRequest item, void* ctx, ItemCallback cb, ItemGone gone), (cP, sub, ts, item, ctx, cb, gone))

COR_MOCK(UA_StatusCode, __UA_Client_call_async, (UA_Client* cP, const UA_NodeId o, const UA_NodeId m, size_t n, const UA_Variant* inV, UA_ClientAsyncServiceCallback cb, void* userP, UA_UInt32* idP), (cP, o, m, n, inV, cb, userP, idP))

#endif  // TEST_MOCKS_H_
