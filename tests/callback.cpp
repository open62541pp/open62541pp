#include <chrono>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "open62541pp/callback.hpp"
#include "open62541pp/server.hpp"

#include "helper/server_client_setup.hpp"

using namespace opcua;

TEST_CASE("Empty callback") {
    Server server;

    const auto id = addTimedCallback(server, nullptr, DateTime::now());
    CAPTURE(id);
    server.runIterate();
    CHECK_NOTHROW(removeCallback(server, id));
}

TEST_CASE("Timed callback") {
    Server server;

    bool executed = false;
    const auto id = addTimedCallback(server, [&] { executed = true; }, DateTime::now());
    CAPTURE(id);
    server.runIterate();
    CHECK(executed == true);

    CHECK_NOTHROW(removeCallback(server, id));
}

TEST_CASE("Repeated callback") {
    Server server;

    size_t counter = 0;
    const auto id = addRepeatedCallback(server, [&] { ++counter; }, 10);
    CAPTURE(id);

    SECTION("Initial interval") {
        counter = 0;
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
        server.runIterate();
        CHECK(counter == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
        server.runIterate();
        CHECK(counter == 2);
    }

    SECTION("Changed interval") {
        counter = 0;
        CHECK_NOTHROW(changeRepeatedCallbackInterval(server, id, 1));
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
        server.runIterate();
        CHECK(counter == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
        server.runIterate();
        CHECK(counter == 2);
    }

    const auto counterBeforeRemove = counter;
    CHECK_NOTHROW(removeCallback(server, id));
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
    server.runIterate();
    CHECK(counter == counterBeforeRemove);
}

TEST_CASE("Timed callback removes itself") {
    Server server;

    // use-after-free of the removed callback is only detected with AddressSanitizer
    CallbackId id = 0;
    const std::string capture(100, 'x');  // heap-allocated capture
    std::string copied;
    id = addTimedCallback(
        server,
        [&, capture] {
            removeCallback(server, id);
            copied = capture;
        },
        DateTime::now()
    );
    CHECK(runIterateUntil(server, [&] { return !copied.empty(); }));
    CHECK(copied == capture);
}

TEST_CASE("Repeated callback removes itself") {
    Server server;

    // use-after-free of the removed callback is only detected with AddressSanitizer
    CallbackId id = 0;
    const std::string capture(100, 'x');  // heap-allocated capture
    size_t counter = 0;
    std::string copied;
    id = addRepeatedCallback(
        server,
        [&, capture] {
            ++counter;
            removeCallback(server, id);
            copied = capture;
        },
        1
    );
    CHECK(runIterateUntil(server, [&] { return counter > 0; }));
    CHECK(copied == capture);
    runIterateUntil(server, [] { return false; }, 50);
    CHECK(counter == 1);
}

TEST_CASE("Repeated callback removes itself and adds a new callback") {
    Server server;

    // use-after-free of the removed callback is only detected with AddressSanitizer
    CallbackId id = 0;
    const std::string capture(100, 'x');  // heap-allocated capture
    size_t counter = 0;
    bool executedNew = false;
    id = addRepeatedCallback(
        server,
        [&, capture] {
            ++counter;
            removeCallback(server, id);
            (void)addTimedCallback(server, [&] { executedNew = true; }, DateTime::now());
            CHECK(capture.size() == 100);
        },
        1
    );
    CHECK(runIterateUntil(server, [&] { return executedNew; }));
    runIterateUntil(server, [] { return false; }, 50);
    CHECK(counter == 1);
}
