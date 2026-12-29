//
// FILE            opcuaSecurityTest.c
//
// Copyright 2026 Seamware
// SPDX-License-Identifier: Apache-2.0
//
// The configuration of the SecureChannel and the user, as the README has it: what the client is made with, and each refusal
//
#include <stdio.h>                                    // snprintf, FILE
#include <string.h>                                   // strstr, strlen

#include <open62541/client_config_default.h>          // UA_ClientConfig_clear
#include <open62541/plugin/create_certificate.h>      // UA_CreateCertificate
#include <open62541/plugin/log_stdout.h>              // UA_Log_Stdout

#include "corAlloc/CorAlloc.h"                        // CorAlloc
#include "corAlloc/corAllocBufferInit.h"              // corAllocBufferInit
#include "corAlloc/corAllocBufferReset.h"             // corAllocBufferReset
#include "corJson/CorJson.h"                          // CorJson
#include "corJson/corJsonCreate.h"                    // corJsonCreate
#include "corJson/corJsonParse.h"                     // corJsonParse

#include "mocks.h"                                    // *Mock
#include "opcuaTest.h"                                // fileMake, filesEnd
#include "../../src/opcuaSecurity.h"                  // opcuaSecurityConfigure

static UA_ClientConfig config;
static char            why[512];



static bool configured(const char* server)
{
  CorAlloc ka;
  CorJson  cj;
  char     buf[8 * 1024];
  char     text[4 * 1024];

  snprintf(text, sizeof(text), "%s", server);
  corAllocBufferInit(&ka, buf, sizeof(buf), 8 * 1024, NULL, "test");
  corJsonCreate(&cj, &ka);
  UA_ClientConfig_clear(&config);
  memset(&config, 0, sizeof(config));

  bool ok = opcuaSecurityConfigure(corJsonParse(&cj, text), &config, why, sizeof(why));

  corAllocBufferReset(&ka, false);
  return ok;
}

static const char* user(void)
{
  static char               text[256];
  UA_UserNameIdentityToken* tP = (UA_UserNameIdentityToken*) config.userIdentityToken.content.decoded.data;

  if (config.userIdentityToken.encoding != UA_EXTENSIONOBJECT_DECODED)
    return "anonymous";

  snprintf(text, sizeof(text), "%.*s/%.*s", (int) tP->userName.length, (char*) tP->userName.data, (int) tP->password.length, (char*) tP->password.data);
  return text;
}

static const char* policy(void)
{
  static char text[128];

  snprintf(text, sizeof(text), "%.*s", (int) config.securityPolicyUri.length, (char*) config.securityPolicyUri.data);
  return text;
}



COR_TEST(noSecurityAndAUser)
{
  char text[512];

  COR_CHECK(configured("{}"));
  COR_CHECK_INT(config.securityMode, UA_MESSAGESECURITYMODE_NONE);
  COR_CHECK_STR(policy(), "http://opcfoundation.org/UA/SecurityPolicy#None");
  COR_CHECK_STR(user(), "anonymous");

  COR_CHECK(configured("{ \"security\": { \"mode\": \"None\" }, \"user\": { \"username\": \"operator\", \"password\": \"a b\" } }"));
  COR_CHECK_STR(user(), "operator/a b");

  //
  // The password is the file's first line
  //
  static const char* file[] = { "secret", "secret\n", "secret\r\n", "secret\nmade 2026-10-17\n" };

  for (unsigned int ix = 0; ix < sizeof(file) / sizeof(file[0]); ix++)
  {
    snprintf(text, sizeof(text), "{ \"user\": { \"username\": \"operator\", \"passwordFile\": \"%s\" } }", fileMake("password", file[ix]));
    COR_CHECK(configured(text));
    COR_CHECK_STR(user(), "operator/secret");
  }

  UA_ClientConfig_clear(&config);
  filesEnd();
}



extern void __lsan_disable(void) __attribute__((weak));
extern void __lsan_enable(void) __attribute__((weak));

static void refused(const char* server, const char* reason)
{
  COR_CHECK(configured(server) == false);
  if (strstr(why, reason) == NULL)
    COR_CHECK_STR(why, reason);
}

#define FILES  "\"certificate\": \"%s\", \"privateKey\": \"%s\", \"applicationUri\": \"urn:x\""

COR_TEST(whatIsRefused)
{
  char        text[2048];
  const char* junk  = fileMake("junk", "no certificate");
  const char* empty = fileMake("empty", "");

  refused("{ \"security\": 1 }", "server.security is an object");
  refused("{ \"security\": { \"mode\": 1 } }", "server.mode is not a non-empty string");
  refused("{ \"security\": { \"mode\": \"Sign\", \"policy\": \"\" } }", "server.policy is not a non-empty string");
  refused("{ \"security\": { \"mode\": \"sign\" } }", "server.security.mode is None, Sign or SignAndEncrypt - not 'sign'");
  refused("{ \"security\": { \"mode\": \"Sign\", \"policy\": \"Basic128Rsa15\" } }", "not 'Basic128Rsa15'");
  refused("{ \"security\": { \"mode\": \"Sign\" } }", "server.security mode Sign needs the client's 'certificate'");
  refused("{ \"security\": { \"mode\": \"Sign\", \"certificate\": 1 } }", "server.certificate is not a non-empty string");

  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", " FILES " } }", junk, junk);
  refused(text, "server.security.trustList is empty");
  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", \"trustList\": [], \"trustAny\": \"true\", " FILES " } }", junk, junk);
  refused(text, "server.security.trustList is empty");
  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", \"trustList\": \"%s\", " FILES " } }", junk, junk, junk);
  refused(text, "server.security.trustList is an array of certificate files");
  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", \"trustAny\": true, " FILES " } }", "/nowhere/c", junk);
  refused(text, "server.security.certificate '/nowhere/c' cannot be read");
  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", \"trustAny\": true, " FILES " } }", junk, empty);
  refused(text, "server.security.privateKey '");
  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", \"trustList\": [ \"%s\", 1 ], " FILES " } }", junk, junk, junk);
  refused(text, "server.security.trustList: '(not a string)' cannot be read");
  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", \"trustList\": [ \"/nowhere/s\" ], " FILES " } }", junk, junk);
  refused(text, "server.security.trustList: '/nowhere/s' cannot be read");
  //
  // Refused, and nobody asked for the key's password on stdin. open62541 1.4 leaks a copy of a key it cannot read
  //
  if (__lsan_disable != NULL) __lsan_disable();
  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", \"trustAny\": true, " FILES " } }", junk, junk);
  refused(text, "the client's certificate and key cannot be used (");
  if (__lsan_enable != NULL) __lsan_enable();

  refused("{ \"user\": \"operator\" }", "server.user is an object");
  refused("{ \"user\": { \"username\": 1, \"password\": \"x\" } }", "server.username is not a non-empty string");
  refused("{ \"user\": { \"username\": \"operator\" } }", "server.user has a 'username' and one of 'password' and 'passwordFile'");
  refused("{ \"user\": { \"username\": \"operator\", \"password\": \"x\", \"passwordFile\": \"y\" } }", "one of 'password' and 'passwordFile'");
  refused("{ \"user\": { \"password\": \"x\" } }", "server.user has a 'username'");
  refused("{ \"user\": { \"username\": \"operator\", \"passwordFile\": \"/nowhere/p\" } }", "server.user.passwordFile '/nowhere/p' cannot be read");
  UA_ClientConfig_clear(&config);
  filesEnd();
}



static void bytesMake(const char* name, const UA_ByteString* bsP, char* path)
{
  strcpy(path, fileMake(name, ""));

  FILE* fP = fopen(path, "w");

  fwrite(bsP->data, 1, bsP->length, fP);
  fclose(fP);
}

static size_t halfRead(void* buf, size_t size, size_t n, FILE* fP)
{
  (void) buf;
  (void) size;
  (void) fP;
  return n / 2;
}

COR_TEST(aSecureChannel)
{
  UA_String     subject[] = { UA_STRING("CN=test") };
  UA_String     alt[]     = { UA_STRING("URI:urn:test:client") };
  UA_ByteString key       = UA_BYTESTRING_NULL;
  UA_ByteString cert      = UA_BYTESTRING_NULL;
  char          keyPath[256];
  char          certPath[256];
  char          text[2048];

  UA_UInt16      bits   = 1024;                       // soon made, and good enough to be configured with
  UA_KeyValueMap params = UA_KEYVALUEMAP_NULL;

  UA_KeyValueMap_setScalar(&params, UA_QUALIFIEDNAME(0, "key-size-bits"), &bits, &UA_TYPES[UA_TYPES_UINT16]);
  COR_CHECK_INT(UA_CreateCertificate(UA_Log_Stdout, subject, 1, alt, 1, UA_CERTIFICATEFORMAT_PEM, &params, &key, &cert), UA_STATUSCODE_GOOD);
  UA_KeyValueMap_clear(&params);
  bytesMake("key", &key, keyPath);
  bytesMake("cert", &cert, certPath);

  static const char* policies[] = { NULL, "Aes128_Sha256_RsaOaep", "Aes256_Sha256_RsaPss" };

  for (int ix = 0; ix < 3; ix++)
  {
    char member[64] = "";
    char uri[128];

    if (policies[ix] != NULL)
      snprintf(member, sizeof(member), "\"policy\": \"%s\", ", policies[ix]);

    snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"SignAndEncrypt\", %s\"certificate\": \"%s\", \"privateKey\": \"%s\", \"applicationUri\": \"urn:test:client\","
             " \"trustList\": [ \"%s\" ] }, \"user\": { \"username\": \"operator\", \"password\": \"x\" } }", member, certPath, keyPath, certPath);
    if (configured(text) == false)
      COR_CHECK_STR(why, "");
    COR_CHECK_INT(config.securityMode, UA_MESSAGESECURITYMODE_SIGNANDENCRYPT);
    snprintf(uri, sizeof(uri), "http://opcfoundation.org/UA/SecurityPolicy#%s", (policies[ix] != NULL) ? policies[ix] : "Basic256Sha256");
    COR_CHECK_STR(policy(), uri);
    COR_CHECK_STR(user(), "operator/x");
    COR_CHECK_INT(config.clientDescription.applicationUri.length, strlen("urn:test:client"));
  }

  snprintf(text, sizeof(text), "{ \"security\": { \"mode\": \"Sign\", \"certificate\": \"%s\", \"privateKey\": \"%s\", \"applicationUri\": \"urn:test:client\","
           " \"trustAny\": true }, \"user\": { \"username\": \"operator\", \"passwordFile\": \"%s\" } }", certPath, keyPath, certPath);
  COR_CHECK(configured(text));
  COR_CHECK_INT(config.securityMode, UA_MESSAGESECURITYMODE_SIGN);

  //
  // Out of memory, or a file that is not read to its end: refused
  //
  int n;

  for (n = 0; n < 20; n++)
  {
    memoryFails(n, false);
    bool ok  = configured(text);
    bool hit = memoryFailed();
    memoryBack();
    if (hit == false)
      break;
    COR_CHECK(ok == false);
    COR_CHECK((strcmp(why, "out of memory") == 0) || (strstr(why, "cannot be read") != NULL));
  }
  COR_CHECK((n >= 5) && (n < 20));

  freadMock = halfRead;
  COR_CHECK(configured(text) == false);
  freadMock = NULL;

  UA_ClientConfig_clear(&config);
  UA_ByteString_clear(&key);
  UA_ByteString_clear(&cert);
  filesEnd();
}
