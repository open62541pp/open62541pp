#include <chrono>
#include <stdexcept>
#include <string_view>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "open62541pp/client.hpp"
#include "open62541pp/config.hpp"
#include "open62541pp/detail/open62541/client.h"
#include "open62541pp/plugin/accesscontrol_default.hpp"
#include "open62541pp/plugin/create_certificate.hpp"
#include "open62541pp/server.hpp"
#include "open62541pp/services/attribute_highlevel.hpp"
#include "open62541pp/services/monitoreditem.hpp"
#include "open62541pp/services/subscription.hpp"
#include "open62541pp/ua/nodeids.hpp"

#include "helper/server_runner.hpp"

using namespace opcua;

constexpr std::string_view localServerUrl{"opc.tcp://localhost:4840"};

TEST_CASE("ClientConfig") {
    ClientConfig config;

    SECTION("setTimeout") {
        config.setTimeout(333);
        CHECK(config->timeout == 333);
    }

    SECTION("setUserIdentityToken") {
        const auto& token = asWrapper<ExtensionObject>(config->userIdentityToken);
        CHECK(token.empty());

        config.setUserIdentityToken(AnonymousIdentityToken{});
        CHECK(token.decodedData<AnonymousIdentityToken>() != nullptr);

        config.setUserIdentityToken(UserNameIdentityToken{});
        CHECK(token.decodedData<UserNameIdentityToken>() != nullptr);

        config.setUserIdentityToken(X509IdentityToken{});
        CHECK(token.decodedData<X509IdentityToken>() != nullptr);

        config.setUserIdentityToken(IssuedIdentityToken{});
        CHECK(token.decodedData<IssuedIdentityToken>() != nullptr);

        CHECK_FALSE(token.empty());
    }

    SECTION("setSecurityMode") {
        config.setSecurityMode(MessageSecurityMode::Sign);
        CHECK(config->securityMode == UA_MESSAGESECURITYMODE_SIGN);
    }

#if UAPP_HAS_AUTHENTICATION_CERTIFICATE && UAPP_HAS_CREATE_CERTIFICATE
    SECTION("setAuthenticationCertificate") {
        const auto cert = createCertificate(
            {String{"C=DE"}, String{"O=open62541pp"}, String{"CN=open62541ppClient@localhost"}},
            {String{"DNS:localhost"}, String{"URI:urn:open62541.client.application"}}
        );

        REQUIRE(config->authSecurityPoliciesSize == 0);
        config.setAuthenticationCertificate(cert.certificate, cert.privateKey);
        // security policies to sign the identity token
        CHECK(config->authSecurityPoliciesSize > 0);
        // identity token with the certificate, the policy id is assigned at runtime
        const auto& token = asWrapper<ExtensionObject>(config->userIdentityToken);
        const auto* identityToken = token.decodedData<X509IdentityToken>();
        REQUIRE(identityToken != nullptr);
        CHECK(identityToken->certificateData() == cert.certificate);
    }
#endif
}

TEST_CASE("Client constructors") {
    SECTION("From native") {
        UA_Client* native = UA_Client_new();
        UA_ClientConfig_setDefault(UA_Client_getConfig(native));
        Client client{native};
    }

    SECTION("From native (nullptr)") {
        UA_Client* native{nullptr};
        CHECK_THROWS(Client{native});
    }
}

TEST_CASE("Client move assignment") {
    Server server;
    ServerRunner serverRunner{server};
    Client client;
    client.connect(localServerUrl);
    UA_Client* native = client.handle();

#ifdef UA_ENABLE_SUBSCRIPTIONS
    SECTION("Delete callbacks of the old client are invoked") {
        bool subDeleted = false;
        bool monDeleted = false;
        Client* wrapper = nullptr;
        const auto sub = services::createSubscription(
            client,
            services::SubscriptionParameters{},
            true,
            {},
            [&](IntegerId) {
                subDeleted = true;
                wrapper = asWrapper(native);
            }
        );
        REQUIRE(sub.responseHeader().serviceResult().isGood());
        const auto mon = services::createMonitoredItemDataChange(
            client,
            sub.subscriptionId(),
            {VariableId::Server_ServerStatus_CurrentTime, AttributeId::Value},
            MonitoringMode::Reporting,
            {},
            {},
            [&](IntegerId, IntegerId) { monDeleted = true; }
        );
        REQUIRE(mon.statusCode().isGood());

        client = Client{};
        CHECK(subDeleted);
        CHECK(monDeleted);
        // callbacks during teardown see the local that owns the old state
        CHECK(wrapper != nullptr);
        CHECK(wrapper != &client);
    }
#endif

    SECTION("State callbacks are invoked for their own client only") {
        int oldDisconnected = 0;
        client.onDisconnected([&] { oldDisconnected++; });

        Client other;
        other.connect(localServerUrl);
        int disconnected = 0;
        int sessionClosed = 0;
        other.onDisconnected([&] { disconnected++; });
        other.onSessionClosed([&] { sessionClosed++; });

        client = std::move(other);
        CHECK(oldDisconnected == 1);
        CHECK(disconnected == 0);
        CHECK(sessionClosed == 0);
        CHECK(client.isConnected());

        client.disconnect();
        CHECK(disconnected == 1);
#if UAPP_OPEN62541_VER_GE(1, 1)
        CHECK(sessionClosed == 1);  // v1.0 has no transition to session disconnected state
#endif
    }

    SECTION("Exception in async handler of the old client is discarded") {
        services::readValueAsync(
            client,
            VariableId::Server_ServerStatus_CurrentTime,
            [](Result<Variant>&) { throw std::runtime_error{"Error"}; }
        );
        client = Client{};
        CHECK_FALSE(client.isConnected());
    }
}

TEST_CASE("Client discovery") {
    Server server;
    ServerRunner serverRunner{server};
    Client client;

    SECTION("Find servers") {
        const auto results = client.findServers(localServerUrl);
        CHECK(results.size() == 1);

        const auto& result = results[0];
        CHECK(result.applicationUri() == "urn:open62541.server.application");
        CHECK(result.productUri() == "http://open62541.org");
        CHECK(result.applicationType() == opcua::ApplicationType::Server);
        CHECK(result.discoveryUrls().size() >= 1);
    }

    SECTION("Get endpoints") {
        const auto endpoints = client.getEndpoints(localServerUrl);
        CHECK(endpoints.size() == 1);

        const auto& endpoint = endpoints[0];
        CHECK(endpoint.endpointUrl() == localServerUrl);
        CHECK(endpoint.serverCertificate() == ByteString{});
        CHECK(endpoint.securityMode() == MessageSecurityMode::None);
        CHECK(endpoint.securityPolicyUri() == "http://opcfoundation.org/UA/SecurityPolicy#None");
        CHECK(
            endpoint.transportProfileUri() ==
            "http://opcfoundation.org/UA-Profile/Transport/uatcp-uasc-uabinary"
        );
    }
}

TEST_CASE("Client connect with AnonymousIdentityToken") {
    Server server;
    ServerRunner serverRunner{server};
    Client client;

    SECTION("Connect with anonymous should succeed") {
        client.config().setUserIdentityToken(AnonymousIdentityToken{});
        CHECK_NOTHROW(client.connect(localServerUrl));
        CHECK(client.isConnected());
    }

    SECTION("Connect with username/password should fail") {
        client.config().setUserIdentityToken(UserNameIdentityToken{"username", "password"});
        CHECK_THROWS(client.connect(localServerUrl));
    }
}

#if UAPP_OPEN62541_VER_GE(1, 3)
TEST_CASE("Client connect with UserNameIdentityToken") {
    AccessControlDefault accessControl{false, {Login{String{"username"}, String{"password"}}}};
    Server server;
    server.config().setAccessControl(accessControl);
#if UAPP_OPEN62541_VER_GE(1, 4)
    server.config()->allowNonePolicyPassword = true;
#endif
    ServerRunner serverRunner{server};
    Client client;

    SECTION("Connect with anonymous should fail") {
        CHECK_THROWS(client.connect(localServerUrl));
    }

    SECTION("Connect with username/password should succeed") {
        client.config().setUserIdentityToken(UserNameIdentityToken{"username", "password"});
        CHECK_NOTHROW(client.connect(localServerUrl));
        CHECK(client.isConnected());
    }
}
#endif

// v1.0 throws BadConnectionClosed for runIterate, bug?
#if UAPP_OPEN62541_VER_GE(1, 1)
TEST_CASE("Client connectAsync/disconnectAsync") {
    Server server;
    ServerRunner serverRunner{server};
    Client client;

    static bool connected = false;  // use static to extend lifetime
    client.onConnected([&] { connected = true; });
    client.onDisconnected([&] { connected = false; });

    const size_t maxIterations = 10;
    CHECK_NOTHROW(client.connectAsync(localServerUrl));
    for (size_t i = 0; i < maxIterations && !connected; ++i) {
        CHECK_NOTHROW(client.runIterate());
    }
    CHECK(connected);

    CHECK_NOTHROW(client.disconnectAsync());
    // disconnectAsync might disconnect immediately (v1.4)
    if (client.isConnected()) {
        for (size_t i = 0; i < maxIterations && connected; ++i) {
            CHECK_NOTHROW(client.runIterate());
        }
        CHECK_FALSE(connected);
    }
}
#endif

#ifdef UA_ENABLE_ENCRYPTION
TEST_CASE("Client encryption") {
    SECTION("Connect to unencrypted server") {
        Server server;
        ServerRunner serverRunner{server};
        Client client(ClientConfig(ByteString{}, ByteString{}, {}, {}));

        client.config().setSecurityMode(MessageSecurityMode::SignAndEncrypt);
        CHECK_THROWS(client.connect(localServerUrl));

        client.config().setSecurityMode(MessageSecurityMode::None);
        CHECK_NOTHROW(client.connect(localServerUrl));
    }

    // TODO...
}
#endif

TEST_CASE("Client run/stop") {
    Server server;
    ServerRunner serverRunner{server};
    Client client;
    client.connect(localServerUrl);

    CHECK_FALSE(client.isRunning());

    auto t = std::thread([&] { client.run(); });
    // wait for thread to execute run method
    std::this_thread::sleep_for(std::chrono::milliseconds{100});

    CHECK(client.isRunning());

    client.stop();
    t.join();  // wait until stopped

    CHECK_FALSE(client.isRunning());
}

TEST_CASE("Client state callbacks") {
    Client client;

    enum class State { Connected, Disconnected, SessionActivated, SessionClosed };
    std::vector<State> states;
    client.onConnected([&] { states.push_back(State::Connected); });
    client.onDisconnected([&] { states.push_back(State::Disconnected); });
    client.onSessionActivated([&] { states.push_back(State::SessionActivated); });
    client.onSessionClosed([&] { states.push_back(State::SessionClosed); });

    SECTION("SecureChannel connect/disconnect") {
#if UAPP_OPEN62541_VER_LE(1, 0)
        client.config()->stateCallback(client.handle(), UA_CLIENTSTATE_CONNECTED);
        client.config()->stateCallback(client.handle(), UA_CLIENTSTATE_DISCONNECTED);
#else
        client.config()->stateCallback(client.handle(), UA_SECURECHANNELSTATE_OPEN, {}, {});
        client.config()->stateCallback(client.handle(), UA_SECURECHANNELSTATE_CLOSED, {}, {});
#endif
        CHECK(states.size() == 2);
        CHECK(states.at(0) == State::Connected);
        CHECK(states.at(1) == State::Disconnected);
    }

    SECTION("Session activate/close") {
#if UAPP_OPEN62541_VER_LE(1, 0)
        client.config()->stateCallback(client.handle(), UA_CLIENTSTATE_SESSION);
        client.config()->stateCallback(client.handle(), UA_CLIENTSTATE_SESSION_DISCONNECTED);
#else
        client.config()->stateCallback(client.handle(), {}, UA_SESSIONSTATE_ACTIVATED, {});
        client.config()->stateCallback(client.handle(), {}, UA_SESSIONSTATE_CLOSED, {});
#endif
        CHECK(states.size() == 2);
        CHECK(states.at(0) == State::SessionActivated);
        CHECK(states.at(1) == State::SessionClosed);
    }

    SECTION("Combined") {
#if UAPP_OPEN62541_VER_GE(1, 1)
        client.config()->stateCallback(
            client.handle(), UA_SECURECHANNELSTATE_OPEN, UA_SESSIONSTATE_ACTIVATED, {}
        );
        CHECK(states.size() == 2);
        CHECK(states.at(0) == State::SessionActivated);  // session state handled first
        CHECK(states.at(1) == State::Connected);
#endif
    }

    client.config()->stateCallback = nullptr;
}

TEST_CASE("Client inactivity callback") {
    Client client;
    bool inactive = false;
    client.onInactive([&] { inactive = true; });
    client.config()->inactivityCallback(client.handle());
    CHECK(inactive);
}

TEST_CASE("Client subscription inactivity callback") {
    Client client;
    bool inactive = false;
    IntegerId subscriptionId = 0;
    client.onSubscriptionInactive([&](IntegerId id) {
        inactive = true;
        subscriptionId = id;
    });
#ifdef UA_ENABLE_SUBSCRIPTIONS
    client.config()->subscriptionInactivityCallback(client.handle(), 11, nullptr);
    CHECK(inactive);
    CHECK(subscriptionId == 11);
#endif
}

TEST_CASE("Client methods") {
    Server server;
    ServerRunner serverRunner{server};
    Client client;
    client.connect(localServerUrl);

    SECTION("namespaceArray") {
        const auto namespaces = client.namespaceArray();
        CHECK(namespaces.size() == 2);
        CHECK(namespaces.at(0) == "http://opcfoundation.org/UA/");
        CHECK(namespaces.at(1) == "urn:open62541.server.application");
    }
}
