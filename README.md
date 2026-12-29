# corOpcuaBridge

An **OPC UA bridge plugin** for the coraine NGSI-LD broker: `opcua.so`, a client of one OPC UA server
(through [open62541](https://www.open62541.org/)). It carries an OPC UA Variable's value into an entity
attribute and back, and an OPC UA Object - with everything it contains - into a graph of entities.

    OPC UA server <-> opcua.so <-> broker <-> Channel       <-> entity attribute   (a Variable)
                                          <-> AssetChannel  <-> entities           (an Object: a model)

**[The guide](doc/guide.md)** - what you configure and what you get, with real examples: Variables and
Objects, the mapping, security step by step, status and troubleshooting, testing against your own server.
This README is the reference.

## Requirements

- **open62541 1.4**, the distribution's: `apt-get install libopen62541-1.4-dev` (to build) or
  `libopen62541-1.4` (to run) - Ubuntu 26.04, Debian 13. Ubuntu 24.04 has no package, and no OPC UA
  bridge. open62541 is linked dynamically and is not part of this repository or its builds.
- **coraine 0.6**, with `COR_FEATURE_ASSET_CHANNELS` for AssetChannels (Channels need no feature).

## Configuration

One `--bridgeConfig` file serves every bridge, one member per alias. The `ngsild` section is the broker's -
it makes the Channels and AssetChannels; `server` is this plugin's.

```json
{ "opcua": { "server": { "url": "opc.tcp://press-17.acme.example:4840",
                         "publishingIntervalMs": 500, "samplingIntervalMs": 250 },
             "ngsild": {
               "topics": {
                 "ns=2;s=Tank1.Level":    { "entityId": "urn:ngsi-ld:Tank:T1", "entityType": "Tank", "attribute": "level" },
                 "ns=2;s=Tank1.Setpoint": { "entityId": "urn:ngsi-ld:Tank:T1", "entityType": "Tank", "attribute": "setpoint" } },
               "assetChannels": {
                 "ns=2;s=Press17": { "entities": "natural", "attributeLayout": "attributes" } } } } }
```

| `server` member | |
|---|---|
| `url` | the server, `opc.tcp://<host>:<port>` - mandatory when there is a `server` |
| `publishingIntervalMs` | the subscription's publishing interval (default 500) |
| `samplingIntervalMs` | each monitored item's sampling interval (default 250) |
| `security`, `user` | the SecureChannel and the user - below; none: SecurityPolicy None, anonymous |

### Security

```json
"server": { "url": "opc.tcp://press-17.acme.example:4840",
            "security": { "mode": "SignAndEncrypt", "policy": "Basic256Sha256",
                          "certificate": "/etc/coraine/opcua/client.der", "privateKey": "/etc/coraine/opcua/client.key",
                          "applicationUri": "urn:example:coraine",
                          "trustList": [ "/etc/coraine/opcua/server.der" ] },
            "user": { "username": "operator", "passwordFile": "/etc/coraine/opcua/password" } }
```

| `security` member | |
|---|---|
| `mode` | `None` (the default), `Sign`, `SignAndEncrypt` - the client connects with this mode only |
| `policy` | `Basic256Sha256` (the default), `Aes128_Sha256_RsaOaep`, `Aes256_Sha256_RsaPss` - this policy only: no fallback to a weaker endpoint the server also offers |
| `certificate`, `privateKey` | the client's, DER or PEM - mandatory for `Sign` and `SignAndEncrypt` |
| `applicationUri` | the URI in the certificate's subjectAltName - mandatory with a certificate; a server refuses a client whose URI does not match |
| `trustList` | the server certificates the client trusts (files). Empty: the bridge does not start |
| `trustAny` | `true`: any server certificate is accepted, and the log says what that means - a server that pretends to be the one meant is not told apart |

`user` - `username` and `password`, or `passwordFile` (the password is the file's first line: it stays out
of the configuration file); none: anonymous. A password is never logged. With mode `None` the log warns
that the password is protected only if the server's user token policy encrypts it.

A refusal shows as each endpoint's `statusReason` - "the OPC UA server ... refused the connection
(BadUserAccessDenied)", "(BadCertificateUntrusted)" - apart from a server that cannot be reached at all.

An **endpoint** is a NodeId as OPC UA writes it (`ns=2;s=Press17`, `ns=1;i=1001`). What it carries is
the node's class:

- **A Variable** (a Channel, `topics`) - in: its value, and each change the server reports (a monitored
  item), the SourceTimestamp the attribute's `observedAt`; out: a value written to the attribute is a Write
  to the Variable, converted to its DataType (Boolean, the integer types within their range, Float,
  Double, String). A value that does not fit is refused before anything is stored - 400.
- **An Object** (an AssetChannel, `assetChannels`) - the object and what it contains, browsed
  (HasComponent, HasOrderedComponent, HasProperty, Organizes) and handed over as the neutral node tree of
  coraine's [AssetChannels](https://github.com/SEAMWARE/coraine/blob/main/doc/asset-channels.md): Objects
  (`object`, `folder` for a FolderType), Variables (`variable`: value, SourceTimestamp, EngineeringUnits as
  the UN/CEFACT code), Methods (`method`: its arguments and its endpoint, below); a node's type name and TypeDefinition; its HasDictionaryEntry
  targets as its `semanticIds` (a string NodeId - an IRDI, a URI - as the string); its other forward
  references as `references`. Then every Variable of the model is monitored, and each change handed over as
  `{ "values": [ ... ] }`. Which nodes become entities, and how, is the broker's mapping.
  With `"channelDirection": "both"` (coraine's AssetChannel write-back) a client's write to an attribute
  made from one of the model's Variables is a Write to that Variable, converted to its DataType - read
  with the model, with its AccessLevel: a value that does not fit is refused (400), a Variable the server
  does not let be written answers 422, nothing stored either way.

A **method** is a service (coraine's [Service Execution](https://github.com/SEAMWARE/coraine/blob/main/doc/service-execution.md),
bridge ABI 11): a Service Registration whose endpoint is `opcua://<object NodeId>/<method NodeId>` is
executed by the bridge - the method called on the object (an OPC UA Call):

```json
{ "type": "ServiceRegistration", "endpoint": "opcua://ns=2;s=Press17/ns=2;s=P17.SetSpeed",
  "entities": [ { "id": "urn:ngsi-ld:PressType:Press17", "type": "PressType" } ],
  "serviceInformation": { "serviceName": "setSpeed" } }
```

In an AssetChannel's model each `method` node carries what registering it takes, and coraine registers it
by itself ([AssetChannels § 4](https://github.com/SEAMWARE/coraine/blob/main/doc/asset-channels.md#4-operations-and-methods-service-execution),
`COR_FEATURE_ASSET_CHANNEL_SERVICES`) - a service of the entity it is in, named by its BrowseName:

```json
{ "node": "method", "id": "ns=2;s=P17.Log", "name": "Log",
  "input":  [ { "name": "lines", "valueType": "xs:string", "array": true } ],
  "output": [ { "name": "count", "valueType": "xs:unsignedInt" } ],
  "endpoint": "opcua://ns=2;s=Press17/ns=2;s=P17.Log" }
```

- **`input`, `output`**: the method's `InputArguments` and `OutputArguments` - the DataType as an XML Schema
  type (Boolean `xs:boolean`, String `xs:string`, SByte/Byte `xs:byte`/`xs:unsignedByte`, Int16..UInt64
  `xs:short`..`xs:unsignedLong`, Float `xs:float`, Double `xs:double`), `array` for a ValueRank of
  dimensions. Another DataType has no `valueType`.
- **`endpoint`**: the object the method is in, and the method. A method with an input argument of a DataType
  the bridge does not convert has none - it is not registered, as it could not be called.

- **The input** is an object, a member per input argument by its name (the method's `InputArguments`),
  each converted to the argument's DataType - a scalar, or an array for an argument of a ValueRank of
  dimensions (0 or more): `{ "speed": 12.5, "ramp": true }`. A missing argument, a member that is no
  argument, a value that does not fit: the execution fails before anything is called. `id` and `type` are the entity's.
- **The output** is an object, each output argument by its name (`OutputArguments`): `{ "previous": 0 }`;
  a method without output arguments has none.
- **A failure** - the method's StatusCode (`BadInvalidState`), a method the server does not have
  (`BadMethodInvalid`), a server that cannot be reached - fails the execution, the ProblemDetails saying
  why (a synchronous service answers 502). A '/' inside a NodeId is written `%2F`.
- A Call cannot be cancelled. One asked for while the server cannot be reached fails at once - it is not
  run once the server is back.

`channelInfo` takes no keys yet: one is refused, and the Channel is dormant.

Without a `server` member the plugin's own Bridge has no connection: it carries nothing (a channel naming it is
dormant, saying so), and the Bridges are those made over the API, below.

### More Bridges - over the broker's API

The file's Bridge (alias `opcua`) is one server. Another server, or another client of the same one, is a
Bridge made over the broker's API (`POST /ngsi-ld/ex/v1/bridges`, bridge ABI 17): its own connection, client
thread and endpoints. Its `bridgeOptions` is the file's `opcua` member without `ngsild` - `server` with all of
the above, `security` and `user` included:

```json
{ "id": "urn:ngsi-ld:ContextBridge:plc2", "type": "ContextBridge", "plugin": "opcua",
  "bridgeOptions": { "server": { "url": "opc.tcp://plc2.acme.example:4840", "publishingIntervalMs": 500 } } }
```

- `server` is mandatory; one that cannot be used (no `url`, a security configuration that is refused, a
  file that cannot be read) is a 400 with the reason. A server that is not up is not refused: its channels
  are dormant until it answers, as for the file's Bridge.
- Channels, DataChannels and AssetChannels name it as their `bridgeId`. An AssetChannel's methods are
  registered as `opcua://plc2/<object NodeId>/<method NodeId>` - the Bridge's name first - and such a
  Service Execution runs on that Bridge's connection. The file's Bridge's stay `opcua://<object>/<method>`.
- A `PATCH` of `bridgeOptions` makes the new connection first (options that cannot be used leave the Bridge
  as it was), then closes the old one; the broker hands the Bridge's channels over again. A method Call
  queued or in flight on the old connection ends `failed`. A `DELETE` closes the connection.
- The log lines name the Bridge: `opcua 'plc2': ...`.

## Behaviour

- **One thread owns the client.** It connects, browses, subscribes, reads and writes; the broker's calls
  are queued to it, and none waits on the server.
- **A server that is not up** does not hold the broker's startup: every endpoint is dormant, its
  `statusReason` "the OPC UA server ... cannot be reached", until the client connects - it tries every 2 s.
  A lost connection is reconnected, and every endpoint set up again (a model is browsed again).
- **Why an endpoint is dormant** is on `GET /ngsi-ld/ex/v1/channels` (and `/assetChannels`): not a NodeId,
  a node the server does not have, or does not answer for, a node that is neither a Variable nor an Object, a
  Variable the server does not monitor, a model it could not be asked all of, a server that cannot be reached, or
  gives no subscription (bridge ABI 12, `channelStatusIn`).
- **A deleted channel** is let go of at once (the same endpoint can be carried again right away); the client's
  thread deletes its monitored items on the server.
- **No echo.** The bridge's own Write comes back from the server as a change; it is not taken in as a
  sample.
- **A model** is cut at 10,000 nodes and at depth 16, and says so in the log.
- open62541's own warnings and errors go to the broker's log.

## Not yet

- A user certificate (X.509 identity token), certificate and trust-list folders, a certificate the
  bridge makes for itself.
- Arrays and structured values on a Write, structured method arguments, `channelInfo` keys (a different sampling
  interval per endpoint).

## Building

    make                    # opcua.so, debug (traces compiled in)
    make BUILD=release
    make contract           # does src/opcuaRegister.c still satisfy corBridge's BridgeDriver.h?
    make server             # test/opcuaTestServer - the tests' OPC UA server
    make install            # to /opt/seamware/plugins/bridge (PLUGIN_DIR=...)

The cor-lib headers are found in `COR_LIBS` (default `..`: the sibling repos, as every cor repo builds), or
the coraine-dev package's source. `OPEN62541=<dir>` builds against open62541 unpacked in `<dir>`
(`<dir>/usr/include`, `<dir>/usr/lib/x86_64-linux-gnu`) instead of the installed one.

## Testing

    make                 # opcua.so
    make unit            # the unit tests: no broker - test/unitTests/, one file per source file
    make unit-san        # ... under the address and undefined-behaviour sanitizers
    make unit-valgrind   # ... those that need no OPC UA server, under valgrind (T="<text> ...": others)
    make test            # the functional tests: a broker with this plugin (python3, curl, mongosh)
    make coverage        # both, and the lines of each source file that they ran

The unit tests register and drive the plugin as the broker does, with corBridge's `bridgeTestBroker` on the
broker's side: it writes down every call the plugin makes, and a test checks what was said. On the other side is
an OPC UA server in the test's own process (`test/unitTests/opcuaTest.c`, open62541): each test makes the nodes it
needs, changes them, and sees what was written to them. What a server does not do by itself - a read not answered,
no subscription, references in pages - and what the system does not - no memory, no thread - is a mock
(`test/unitTests/mocks.h`).

`make test` starts the tests' OPC UA server (`test/opcuaTestServer.c`: a press and a tank, its SourceTimestamps fixed,
its values changed and its Writes recorded by the tests; secure, with certificates and a password it makes
for the run, for the security test) on port 14840, and `coraine` (from `PATH`) on port
19026 with ramDB, loading `./opcua.so` by path, and runs `test/funcTests/cases/*.test` with corTest.
`OPCUA_BROKER`, `OPCUA_PORT`, `OPCUA_SERVER`, `OPCUA_SERVER_PORT`, `OPCUA_TEST_DIR` and `OPCUA_DB_ARGS`
override; the logs are in `/tmp/opcua-bridge-test/`.

`bridge_opcua_crud` (Bridges made over the API) runs the broker on mongoc, the store that keeps Bridges:
MongoDB on `COR_MONGO_HOST`:`COR_MONGO_PORT` (default `localhost:27017`), its database `opcuaCrudTest`
dropped before and after.

## Running

    coraine --bridges opcua --bridgeConfig bridges.json            # installed in <plugin dir>/bridge
    coraine --bridges $PWD/opcua.so --bridgeConfig bridges.json    # a path: used as it is

## Further reading

- [corBridge](https://github.com/SEAMWARE-cor/corBridge) - the bridge contract
- coraine: [AssetChannels](https://github.com/SEAMWARE/coraine/blob/main/doc/asset-channels.md),
  [plugin architecture](https://github.com/SEAMWARE/coraine/blob/main/doc/plugin-architecture.md)
- [corBridgeTemplate](https://github.com/SEAMWARE-cor/corBridgeTemplate) - where this bridge started

---

Copyright 2026 Seamware · Apache-2.0. open62541 is MPL-2.0, linked dynamically, not distributed here.
